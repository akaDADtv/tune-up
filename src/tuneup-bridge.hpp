/*
Tune-Up
Copyright (C) 2026 akaDAD

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>
*/

#pragma once

#include <QObject>
#include <QString>

/* Receives messages from the report page. The page can't call the plug-in
 * directly, so it changes its own title to a short command and OBS's
 * built-in browser reports every title change here. */
class TuneUpBridge : public QObject {
	Q_OBJECT

public:
	using Handler = void (*)(const QString &);

	explicit TuneUpBridge(Handler handler_, QObject *parent = nullptr) : QObject(parent), handler(handler_) {}

public slots:
	void onTitleChanged(const QString &title)
	{
		if (handler)
			handler(title);
	}

private:
	Handler handler;
};
