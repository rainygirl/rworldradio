#include "Favorites.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <Directory.h>
#include <FindDirectory.h>
#include <Path.h>

#include <syslog.h>

namespace {

BPath
FavoritesPath()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return BPath();
	path.Append("RWorldRadio");
	create_directory(path.Path(), 0755);
	path.Append("favorites");
	return path;
}

} // namespace

Favorites::Favorites()
{
}

std::string
Favorites::KeyFor(const Station& station)
{
	return station.uuid.empty() ? station.url : station.uuid;
}

void
Favorites::Load()
{
	fKeys.clear();
	BPath path = FavoritesPath();
	if (path.InitCheck() != B_OK)
		return;
	FILE* file = fopen(path.Path(), "r");
	if (file == NULL)
		return;
	char line[4096];
	while (fgets(line, sizeof(line), file) != NULL) {
		line[strcspn(line, "\r\n")] = '\0';
		if (line[0] != '\0'
			&& std::find(fKeys.begin(), fKeys.end(), line) == fKeys.end())
			fKeys.push_back(line);
	}
	fclose(file);
}

bool
Favorites::Contains(const Station& station) const
{
	std::string key = KeyFor(station);
	return !key.empty()
		&& std::find(fKeys.begin(), fKeys.end(), key) != fKeys.end();
}

bool
Favorites::Toggle(const Station& station)
{
	std::string key = KeyFor(station);
	if (key.empty())
		return false;
	std::vector<std::string>::iterator it
		= std::find(fKeys.begin(), fKeys.end(), key);
	bool starred = it == fKeys.end();
	if (starred)
		fKeys.push_back(key);
	else
		fKeys.erase(it);
	Save();
	return starred;
}

// Written to a temporary file and renamed over the old one, so a crash or
// a full disk never leaves half a list behind.
bool
Favorites::Save() const
{
	BPath path = FavoritesPath();
	if (path.InitCheck() != B_OK)
		return false;
	std::string target = path.Path();
	std::string temporary = target + ".new";
	FILE* file = fopen(temporary.c_str(), "w");
	if (file == NULL) {
		syslog(LOG_WARNING, "rworldradio: cannot write %s", temporary.c_str());
		return false;
	}
	bool ok = true;
	for (size_t i = 0; i < fKeys.size(); i++) {
		if (fprintf(file, "%s\n", fKeys[i].c_str()) < 0)
			ok = false;
	}
	if (fclose(file) != 0)
		ok = false;
	if (!ok || rename(temporary.c_str(), target.c_str()) != 0) {
		syslog(LOG_WARNING, "rworldradio: cannot save %s", target.c_str());
		remove(temporary.c_str());
		return false;
	}
	return true;
}
