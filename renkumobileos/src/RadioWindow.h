#ifndef RWORLDRADIO_MOBILE_RADIO_WINDOW_H
#define RWORLDRADIO_MOBILE_RADIO_WINDOW_H

#include <Window.h>

#include "RadioPlayer.h"

class BMessageRunner;
class RadioView;

// A full screen, borderless window holding the RadioView. It owns the
// player, loads the station list in a thread and forwards the player's
// status to the view.
class RadioWindow : public BWindow {
public:
	static const uint32 kMsgShow = 'rwSh';

	RadioWindow();
	~RadioWindow();

	void MessageReceived(BMessage* message);
	bool QuitRequested();

private:
	static const uint32 kMsgLoadDone = 'ldDn';
	static const uint32 kMsgTick = 'tick';

	static status_t LoadThreadEntry(void* cookie);

	RadioPlayer fPlayer;
	RadioView* fView;
	BMessageRunner* fTicker;
};

#endif
