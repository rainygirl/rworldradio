#include "KeyboardView.h"

#include <Messenger.h>

#include <cstring>

#include "RenkuMobileUI.h"

using namespace renku;

namespace {

const char* kKeyRows[3][4] = {
	{ "1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm" },
	{ "1234567890", "QWERTYUIOP", "ASDFGHJKL", "ZXCVBNM" },
	{ "1234567890", "-/:;()$&@\"", ".,?!'#%^*+", "=_\\|~<>[]" },
};

// the shell keyboard's colours
#ifdef RENKU_MOBILE_LIGHT
const rgb_color kBackground = {152, 152, 152, 255};
const rgb_color kKey = {232, 232, 232, 255};
const rgb_color kKeySpecial = {192, 192, 192, 255};
#else
const rgb_color kBackground = {20, 20, 20, 255};
const rgb_color kKey = {68, 68, 68, 255};
const rgb_color kKeySpecial = {44, 44, 44, 255};
#endif

// the bottom row: shift, symbols, space, delete, search
const float kBottomWidths[] = { 0.15f, 0.15f, 0.36f, 0.15f, 0.19f };

const float kKeyHeight = 44;
const float kRowGap = 8;
const float kKeyGap = 6;


// a BeOS key: a bevelled, slightly rounded block with a dark edge under it
void
DrawKey(BView* view, BRect key, rgb_color color)
{
	float unit = Unit();
	view->SetHighColor(kBevelDark);
	view->FillRoundRect(key.OffsetByCopy(0, unit), 3 * unit, 3 * unit);
	view->SetHighColor(color);
	view->FillRoundRect(key, 3 * unit, 3 * unit);
	StrokeBevel(view, key.InsetByCopy(unit, unit), false,
		tint_color(color, B_LIGHTEN_2_TINT), tint_color(color, B_DARKEN_1_TINT));
}

} // namespace


KeyboardView::KeyboardView(BRect frame, BHandler* target)
	:
	BView(frame, "keyboard", B_FOLLOW_LEFT_RIGHT | B_FOLLOW_BOTTOM,
		B_WILL_DRAW),
	fTarget(target),
	fLayer(0)
{
	SetViewColor(kBackground);
}


float
KeyboardView::PreferredHeight()
{
	float unit = Unit();
	return 5 * (kKeyHeight + kRowGap) * unit + kRowGap * unit + SafeBottom();
}


BRect
KeyboardView::_KeyRect(int32 row, int32 index, int32 count) const
{
	float unit = Unit();
	float gap = kKeyGap * unit;
	float keyWidth = (Bounds().Width() - gap) / 10 - gap;
	float rowWidth = count * (keyWidth + gap) - gap;
	float left = (Bounds().Width() - rowWidth) / 2 + index * (keyWidth + gap);
	float top = kRowGap * unit + row * (kKeyHeight + kRowGap) * unit;
	return BRect(left, top, left + keyWidth, top + kKeyHeight * unit);
}


BRect
KeyboardView::_BottomKey(int32 index) const
{
	float unit = Unit();
	float gap = kKeyGap * unit;
	float top = kRowGap * unit + 4 * (kKeyHeight + kRowGap) * unit;
	float total = Bounds().Width() - 2 * gap;
	float left = gap;
	for (int32 i = 0; i < index; i++)
		left += total * kBottomWidths[i];
	float width = total * kBottomWidths[index] - gap;
	return BRect(left, top, left + width, top + kKeyHeight * unit);
}


void
KeyboardView::Draw(BRect updateRect)
{
	renku::SetFont(this, 20);
	for (int32 row = 0; row < 4; row++) {
		const char* keys = kKeyRows[fLayer][row];
		int32 count = strlen(keys);
		for (int32 i = 0; i < count; i++) {
			BRect key = _KeyRect(row, i, count);
			DrawKey(this, key, kKey);
			char label[2] = { keys[i], 0 };
			SetHighColor(kInk);
			DrawText(this, label, key, 1);
		}
	}

	const char* labels[] = { fLayer == 1 ? "SHIFT" : "shift",
		fLayer == 2 ? "abc" : "#+=", "space", "del", "search" };
	renku::SetFont(this, 15, kWeightBold);
	for (int32 i = 0; i < 5; i++) {
		BRect key = _BottomKey(i);
		DrawKey(this, key, i == 4 ? kYellow : kKeySpecial);
		SetHighColor(i == 4 ? kOnYellow : kInk);
		DrawText(this, labels[i], key, 1);
	}
}


void
KeyboardView::MouseDown(BPoint where)
{
	float unit = Unit();
	BMessage message(kMsgKey);

	for (int32 row = 0; row < 4; row++) {
		const char* keys = kKeyRows[fLayer][row];
		int32 count = strlen(keys);
		for (int32 i = 0; i < count; i++) {
			if (!_KeyRect(row, i, count).InsetByCopy(-3 * unit, -4 * unit)
					.Contains(where))
				continue;
			char text[2] = { keys[i], 0 };
			message.AddString("key", text);
			BMessenger(fTarget).SendMessage(&message);
			if (fLayer == 1) {
				fLayer = 0;
				Invalidate();
			}
			return;
		}
	}

	for (int32 i = 0; i < 5; i++) {
		BRect key = _BottomKey(i).InsetByCopy(-kKeyGap * unit / 2,
			-4 * unit);
		if (!key.Contains(where))
			continue;
		switch (i) {
			case 0:
				fLayer = fLayer == 1 ? 0 : 1;
				Invalidate();
				return;
			case 1:
				fLayer = fLayer == 2 ? 0 : 2;
				Invalidate();
				return;
			case 2:
				message.AddString("key", " ");
				break;
			case 3:
				message.AddInt32("special", kKeyBackspace);
				break;
			default:
				message.AddInt32("special", kKeyEnter);
				break;
		}
		BMessenger(fTarget).SendMessage(&message);
		return;
	}
}
