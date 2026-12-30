#ifndef KANSO_AVDTP_H
#define KANSO_AVDTP_H

#include <SupportDefs.h>

#include <functional>
#include <vector>

// Agrees with a speaker or headset on how to send it sound: which of its
// inputs to use, the format, and when to start and stop. The sound itself
// goes over a second channel, which the caller opens or accepts.
//
// It works on one connected signalling channel and has no thread of its own.
// The other side may ask things at any time; those are answered while a call
// here waits, and by Serve().
class Avdtp {
public:
	typedef std::vector<uint8> Bytes;

	enum State {
		kIdle,
		kConfigured,
		kOpen,			// the sound channel may be connected now
		kStreaming,
		kGone			// the device hung up or gave no answer
	};

	// Picks a format out of the SBC formats the device takes. False when
	// none of them will do.
	typedef std::function<bool(const Bytes& offered, Bytes* chosen)> Chooser;

	// ours holds the SBC formats this side can send. The channel is
	// borrowed.
								Avdtp(int channel, const Bytes& ours,
									const Chooser& choose);

			// Finds a free SBC input, sets the format and opens it.
			status_t			Open();
			status_t			Start();
			status_t			Suspend();
			void				Close();

			// Answers what the other side asks, for up to this long.
			// Returns early when that changed the state.
			State				Serve(int milliseconds);

			State				GetState() const { return fState; }
			// The format in use, from kConfigured on.
			const Bytes&		Format() const { return fFormat; }
			// How late the device plays, in microseconds, or -1.
			int32				Delay() const { return fDelay; }

private:
	struct Packet {
		uint8			label = 0;
		uint8			kind = 0;
		uint8			signal = 0;
		Bytes			body;
	};

			bool				_Receive(int milliseconds, Packet* packet);
			bool				_Send(uint8 label, uint8 kind, uint8 signal,
									const Bytes& body);
			status_t			_Ask(uint8 signal, const Bytes& body,
									Bytes* answer);
			void				_Answer(const Packet& request);
			status_t			_Configure(uint8 input);
			void				_Reset();

			int					fChannel;
			Bytes				fOurs;
			Chooser				fChoose;
			State				fState;
			uint8				fLabel;
			uint8				fRemote;
			Bytes				fFormat;
			int32				fDelay;
			// A message that comes in several packets.
			Packet				fPartial;
			int					fPartsLeft;
};

#endif
