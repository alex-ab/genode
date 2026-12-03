/*
 * \brief  Sculpt network management
 * \author Norman Feske
 * \date   2018-04-30
 */

/*
 * Copyright (C) 2018 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _NETWORK_H_
#define _NETWORK_H_

/* Genode includes */
#include <base/attached_rom_dataspace.h>
#include <os/reporter.h>

/* local includes */
#include <model/board_info.h>
#include <view/network_widget.h>
#include <runtime.h>
#include <keyboard_focus.h>
#include <managed_config.h>

namespace Sculpt { struct Network; }


struct Sculpt::Network : Noncopyable
{
	Vfs &_vfs;

	Allocator &_alloc;

	struct Action : Interface
	{
		virtual void network_state_changed() = 0;
		virtual void wifi_connect_enter() = 0;
	};

	struct Info : Interface
	{
		virtual bool ap_list_hovered() const = 0;
	};

	Action     &_action;
	Info const &_info;

	Nic_state _nic_state { };

	Wpa_passphrase wpa_passphrase { };

	Access_point::Ssid _current_ssid    { },
	                   _configured_ssid { }; /* may have been manually edited */

	/* GUl state */
	Ap_selector_widget::State _ap_selector { .unfolded = true, .selected = { } };

	Vfs::Handler<Network> _wlan_accesspoints_rom {
		_vfs, "/report/wifi/accesspoints", *this, &Network::_handle_wlan_accesspoints };

	Vfs::Handler<Network> _wlan_state_rom {
		_vfs, "/report/wifi/state", *this, &Network::_handle_wlan_state };

	Vfs::Handler<Network> _network_state_rom {
		_vfs, "/report/network/state", *this, &Network::_handle_network_state };

	Vfs::Handler<Network> _wifi_config {
		_vfs, "/model/child/wifi", *this, &Network::_handle_wifi_config };

	Access_points _access_points { };

	Wifi_connection _wifi_connection = Wifi_connection::disconnected_wifi_connection();

	bool ready() const { return _nic_state.ready(); }

	void handle_key_press(Codepoint);

	void _handle_wlan_accesspoints(Node const &);
	void _handle_wlan_state(Node const &);
	void _handle_network_state(Node const &);
	void _handle_wifi_config(Node const &);

	void wifi_select(Access_point::Bssid const &);
	void wifi_deselect() { _ap_selector.unfolded = true; }
	void wifi_connect();
	void wifi_disconnect();

	Access_point::Ssid selected_ssid() const { return _ap_selector.selected; }

	Network(Vfs &vfs, Allocator &alloc, Action &action, Info const &info)
	:
		_vfs(vfs), _alloc(alloc), _action(action), _info(info)
	{ }
};

#endif /* _NETWORK_H_ */
