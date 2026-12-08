#ifndef RWORLDRADIO_MOBILE_RADIO_VIEW_H
#define RWORLDRADIO_MOBILE_RADIO_VIEW_H

#include <String.h>
#include <View.h>

class BMessageRunner;

#include <map>
#include <string>
#include <vector>

#include "RadioPlayer.h"
#include "Station.h"

class RadioPlayer;
class KeyboardView;

// The whole phone screen of the app, drawn in the Renku Mobile design
// (RenkuMobileUI.h): status bar, yellow tab, a pivot of Countries /
// Favorites / Recent, flat lists, and the now-playing sheet at the bottom.
// A country opens its stations as a pushed screen.
class RadioView : public BView {
public:
	RadioView(BRect frame, RadioPlayer* player);

	void Draw(BRect updateRect);
	void MouseDown(BPoint where);
	void MouseMoved(BPoint where, uint32 transit, const BMessage* drag);
	void MouseUp(BPoint where);
	~RadioView();
	void FrameResized(float width, float height);
	void MessageReceived(BMessage* message);
	void KeyDown(const char* bytes, int32 numBytes);

	void SetStations(const std::map<std::string, std::vector<Station> >& byCountry);
	void SetLoadError(const std::string& error);
	void SetPlayerState(int32 state, const std::string& detail);
	void Tick(float level);

private:
	enum Screen {
		kScreenRoot,
		kScreenCountry,
		kScreenSearch
	};

	// a search result row: a country (station NULL) or a station
	struct SearchResult {
		std::string		country;
		const Station*	station;
	};

	enum Pivot {
		kPivotCountries = 0,
		kPivotFavorites,
		kPivotRecent,
		kPivotCount
	};

	float _ListTop() const;
	float _ListBottom() const;
	float _RowHeight() const;
	int32 _CountRows() const;
	const Station* _StationAt(int32 index) const;
	BRect _PivotLabel(int32 index);
	BRect _NowPlayingFrame() const;
	BRect _StarButton() const;
	BRect _SearchField() const;
	BRect _PlayButton() const;
	float _MaxScroll() const;

	void _DrawPivot();
	void _DrawList(BRect updateRect);
	void _DrawEmpty(const char* text);
	void _DrawNowPlaying();

	void _Tapped(BPoint where);
	void _Back();
	void _SetPivot(int32 pivot);
	void _Play(const Station& station);
	void _ToggleFavorite();
	void _OpenCountry(const std::string& country, bool fromSearch);
	void _OpenSearch();
	void _Search();
	void _ShowKeyboard(bool show);
	bool _IsFavorite(const std::string& uuid) const;

	void _LoadLists();
	void _SaveList(const char* name, const std::vector<std::string>& list);
	void _UpdateStatusIcons();

	RadioPlayer* fPlayer;

	Screen fScreen;
	int32 fPivot;
	float fScroll;
	float fRootScroll;
	std::string fCountry;
	bool fCountryFromSearch;

	std::string fQuery;
	std::vector<SearchResult> fResults;
	float fSearchScroll;
	KeyboardView* fKeyboard;
	BRect fSearchButton;

	bool fLoaded;
	std::string fLoadError;
	std::vector<std::string> fCountries;
	std::map<std::string, std::vector<Station> > fByCountry;
	std::map<std::string, Station> fByUuid;
	std::vector<std::string> fFavorites;
	std::vector<std::string> fRecent;

	Station fCurrent;
	bool fHasCurrent;
	int32 fState;
	std::string fDetail;
	float fLevel;

	int32 fWifiBars;
	bool fBluetooth;
	int32 fTicks;

	// touch tracking
	BPoint fDownPoint;
	float fDownScroll;
	bool fTracking;
	int32 fAxis;		// 0 undecided, 1 vertical (scroll), 2 horizontal
	int32 fPressedRow;

	// a fling: the list goes on after the finger lifts
	void _Sample(float y);
	bool _StopFling();
	void _Fling();
	struct Sample { float y; bigtime_t when; };
	static const int32 kSamples = 8;
	Sample fSamples[kSamples];
	int32 fSampleCount;
	float fVelocity;		// points per second, down the list
	BMessageRunner* fFlingRunner;
	bigtime_t fFlingTime;
};

#endif
