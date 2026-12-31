/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include "Worker.h"

#include <condition_variable>
#include <deque>
#include <mutex>

#include <pthread.h>


struct Worker::Shared {
	std::mutex				lock;
	std::condition_variable	changed;
	std::deque<Job>			jobs;
	std::deque<Done>		done;
	bool					quit = false;
	BMessenger				target;
	uint32					wake = 0;
};


Worker::Worker(const BMessenger& target, uint32 wake)
	:
	fShared(std::make_shared<Shared>())
{
	fShared->target = target;
	fShared->wake = wake;

	// The thread keeps its own reference: a job that waits for a service
	// may outlive the window.
	std::shared_ptr<Shared>* own = new std::shared_ptr<Shared>(fShared);
	pthread_t thread;
	if (pthread_create(&thread, NULL, _Run, own) == 0)
		pthread_detach(thread);
	else
		delete own;
}


Worker::~Worker()
{
	std::lock_guard<std::mutex> guard(fShared->lock);
	fShared->quit = true;
	fShared->jobs.clear();
	fShared->done.clear();
	fShared->changed.notify_all();
}


void
Worker::Add(const Job& job)
{
	std::lock_guard<std::mutex> guard(fShared->lock);
	fShared->jobs.push_back(job);
	fShared->changed.notify_all();
}


void
Worker::Drain()
{
	std::deque<Done> done;
	{
		std::lock_guard<std::mutex> guard(fShared->lock);
		done.swap(fShared->done);
	}
	for (Done& one : done) {
		if (one)
			one();
	}
}


void*
Worker::_Run(void* data)
{
	std::shared_ptr<Shared> shared
		= *static_cast<std::shared_ptr<Shared>*>(data);
	delete static_cast<std::shared_ptr<Shared>*>(data);

	std::unique_lock<std::mutex> guard(shared->lock);
	while (!shared->quit) {
		if (shared->jobs.empty()) {
			shared->changed.wait(guard);
			continue;
		}
		Job job = shared->jobs.front();
		shared->jobs.pop_front();
		guard.unlock();
		Done done = job();
		guard.lock();
		if (shared->quit)
			break;
		shared->done.push_back(done);
		shared->target.SendMessage(shared->wake);
	}
	return NULL;
}
