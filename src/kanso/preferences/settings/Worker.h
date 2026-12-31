/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_SETTINGS_WORKER_H
#define KANSO_SETTINGS_WORKER_H


#include <functional>
#include <memory>

#include <Messenger.h>


// Runs jobs one after another away from the window, so a slow service
// never freezes it. What a job returns runs in the window: the window calls
// Drain() when `wake` arrives.
class Worker {
public:
	typedef std::function<void()> Done;
	typedef std::function<Done()> Job;

								Worker(const BMessenger& target, uint32 wake);
								~Worker();

			void				Add(const Job& job);
			void				Drain();

private:
			struct Shared;
	static	void*				_Run(void* data);

			std::shared_ptr<Shared>	fShared;
};


#endif	// KANSO_SETTINGS_WORKER_H
