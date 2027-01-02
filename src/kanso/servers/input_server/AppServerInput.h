#pragma once

#include <kanso/input/InputProtocol.h>

#include <SupportDefs.h>

#include <pthread.h>

// SEQPACKET client of \0kanso/<uid>/service/app_server_input.
class AppServerInput {
public:
								AppServerInput(void (*onScreen)(int width,
										int height, void* user), void* user);
								~AppServerInput();

			status_t			Connect();
			void				Close();
			status_t			Send(const kanso_input_event* events, int count);

	// Takes a new screen size, if app_server sent one. Call it before an
	// event is scaled to the screen. Any thread may.
			void				UpdateScreen();

private:
			status_t			_Connect();
			void				_Close();
			status_t			_Send(const kanso_input_event* events,
									int count);
			status_t			DrainScreen();

			void				(*fOnScreen)(int width, int height, void* user);
			void*				fUser;
			int					fFd;
			pthread_mutex_t		fLock;
};
