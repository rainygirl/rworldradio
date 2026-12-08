#ifndef RWORLDRADIO_MOBILE_KEYBOARD_VIEW_H
#define RWORLDRADIO_MOBILE_KEYBOARD_VIEW_H

#include <View.h>

// The on-screen keyboard of the search screen, the RenkuMobileOS shell's
// (BeOS keys, three layers): each tap sends kMsgKey to the target, with
// "key" (the text) or "special" (kKeyBackspace, kKeyEnter).
enum {
	kMsgKey = 'rwKy'
};

enum {
	kKeyBackspace = 1,
	kKeyEnter
};

class KeyboardView : public BView {
public:
	KeyboardView(BRect frame, BHandler* target);

	void Draw(BRect updateRect);
	void MouseDown(BPoint where);

	static float PreferredHeight();

private:
	BRect _KeyRect(int32 row, int32 index, int32 count) const;
	BRect _BottomKey(int32 index) const;

	BHandler* fTarget;
	int32 fLayer;		// 0 lower, 1 upper, 2 symbols
};

#endif
