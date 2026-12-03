/*
 * \brief  Connection state of the wireless driver
 * \author Norman Feske
 * \date   2018-05-08
 */

/*
 * Copyright (C) 2018 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _MODEL__WIFI_CONNECTION_H_
#define _MODEL__WIFI_CONNECTION_H_

#include "access_point.h"

namespace Sculpt { struct Wifi_connection; }


struct Sculpt::Wifi_connection
{
	enum State { DISCONNECTED, CONNECTING, CONNECTED };

	State state;

	bool auth_failure;

	Access_point::Bssid bssid;
	Access_point::Ssid  ssid;

	/**
	 * Create 'Wifi_connection' object from 'state' report
	 */
	static Wifi_connection from_node(Node const &node)
	{
		Wifi_connection result { };

		bool connected    = false;
		bool connecting   = false;
		bool auth_failure = false;

		node.with_optional_sub_node("accesspoint", [&] (Node const &ap) {
			connected    = (ap.attribute_value("state", String<32>()) == "connected");
			connecting   = (ap.attribute_value("state", String<32>()) == "connecting");
			auth_failure =  ap.attribute_value("auth_failure", false);

			if (!connected && !connecting)
				result = { .state = DISCONNECTED,
				           .auth_failure = auth_failure,
				           .bssid = { },
				           .ssid  = { } };

			else
				result = { .state = connected ? CONNECTED : CONNECTING,
				           .auth_failure = false,
				           .bssid = ap.attribute_value("bssid", Access_point::Bssid()),
				           .ssid  = ap.attribute_value("ssid",  Access_point::Ssid()) };
		});
		return result;
	}

	bool operator == (Wifi_connection const &other) const
	{
		return state == other.state && auth_failure == other.auth_failure
		    && bssid == other.bssid && ssid         == other.ssid;
	}

	static Wifi_connection disconnected_wifi_connection() { return { }; }

	bool connected()  const { return state == CONNECTED;  }
	bool connecting() const { return state == CONNECTING; }
};

#endif /* _MODEL__WIFI_CONNECTION_H_ */
