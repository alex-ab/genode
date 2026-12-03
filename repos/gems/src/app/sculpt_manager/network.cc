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

/* local includes */
#include <network.h>


void Sculpt::Network::handle_key_press(Codepoint code)
{
	enum { BACKSPACE = 8, ENTER = 10 };
	if (code.value == BACKSPACE)
		wpa_passphrase.remove_last_character();
	else if (code.value == ENTER) {
		if (wpa_passphrase.suitable_for_connect())
			_action.wifi_connect_enter();
	}
	else if (code.valid())
		wpa_passphrase.append_character(code);

	/*
	 * Keep updating the passphase when pressing keys after
	 * clicking the connect button once.
	 */
	if (_wifi_connection.state == Wifi_connection::CONNECTING)
		wifi_connect();

	_action.network_state_changed();
}


void Sculpt::Network::_handle_wlan_accesspoints(Node const &accesspoints)
{
	bool const initial_scan = !accesspoints.has_sub_node("accesspoint");

	/* suppress updating the list while the access-point list is hovered */
	if (!initial_scan && _info.ap_list_hovered())
		return;

	auto protection_from_node = [&] (Node const &node) {
		auto const protection = node.attribute_value("protection", String<16>());

		if (protection == "WPA" || protection == "WPA2")
			return Access_point::Protection::WPA_PSK;

		if (protection == "WPA3")
			return Access_point::Protection::WPA3_PSK;

		return Access_point::Protection::UNPROTECTED;
	};

	_access_points.update_from_node(accesspoints,

		/* create */
		[&] (Node const &node) -> Access_point &
		{
			return *new (_alloc)
				Access_point(node.attribute_value("bssid", Access_point::Bssid()),
				             node.attribute_value("ssid",  Access_point::Ssid()),
				             protection_from_node(node));
		},

		/* destroy */
		[&] (Access_point &ap) { destroy(_alloc, &ap); },

		/* update */
		[&] (Access_point &ap, Node const &node)
		{
			ap.quality = node.attribute_value("quality", 0U);
		}
	);

	_action.network_state_changed();
}


void Sculpt::Network::_handle_wlan_state(Node const &state)
{
	Wifi_connection const orig = _wifi_connection;
	_wifi_connection = Wifi_connection::from_node(state);
	if (orig == _wifi_connection)
		return;

	/* reset UI state if /model/child/wifi is manually changed */
	if (_current_ssid != _configured_ssid) {
		_current_ssid  = _configured_ssid;
		_ap_selector = { };
	}

	switch (_wifi_connection.state) {
	case Wifi_connection::State::DISCONNECTED:
		if (_ap_selector.selected.length() <= 1)
			_ap_selector.unfolded = true;
		break;
	case Wifi_connection::State::CONNECTING:
	case Wifi_connection::State::CONNECTED:
		_ap_selector.unfolded = false;
		break;
	}

	_action.network_state_changed();
}


void Sculpt::Network::_handle_wifi_config(Node const &node)
{
	using Ssid = Access_point::Ssid;

	_configured_ssid = node.with_sub_node("network",
		[&] (Node const &n) { return n.attribute_value("ssid", Ssid()); },
		[&]                 { return Ssid(); });

	_action.network_state_changed();
}


void Sculpt::Network::_handle_network_state(Node const &state)
{
	Nic_state const orig = _nic_state;
	_nic_state = Nic_state::from_node(state);

	/* if the nic state becomes ready, consider spawning the update subsystem */
	if (_nic_state.ipv4 != orig.ipv4 || orig.ready() != _nic_state.ready())
		_action.network_state_changed();
}


void Sculpt::Network::wifi_select(Access_point::Bssid const &selected)
{
	if (selected != _wifi_connection.bssid) {
		wifi_disconnect();
		_ap_selector.selected = selected;
	}
	_ap_selector.unfolded = false;
}


void Sculpt::Network::wifi_connect()
{
	_current_ssid = { };
	_access_points.for_each([&] (Access_point const &ap) {
		if (ap.bssid != _ap_selector.selected)
			return;

		_current_ssid = ap.ssid;

		/*
		 * The wifi driver reports SSIDs with '|' characters quoted.
		 * So it is safe to embedd those values in HID.
		 */
		_vfs.edit("/model/child/wifi", [&] (Hid_edit &edit) {

			edit.remove(String<200> {"wifi | : network" });

			edit.append(String<200> {"wifi"}, [&] (Generator &g) {
				g.node("network", [&]() {
					g.attribute("ssid", ap.ssid);

					if (!ap.wpa_protected())
						return;

					using P = Access_point::Protection;
					bool const wpa3 = ap.protection == P::WPA3_PSK;

					g.attribute("protection", wpa3 ? "WPA3" : "WPA2");
					String<128> const psk(wpa_passphrase);
					g.attribute("passphrase", psk);
				});
			});
		});
	});

	if (_current_ssid.length() > 1)
		_ap_selector.unfolded = false;
}


void Sculpt::Network:: wifi_disconnect()
{
	/*
	 * Reflect state change immediately to the user interface even
	 * if the wifi driver will take a while to perform the disconnect.
	 */
	_wifi_connection = Wifi_connection::disconnected_wifi_connection();

	_vfs.edit("/model/child/wifi", [&] (Hid_edit &edit) {
		edit.remove(String<200> {"wifi | : network" }); });
}
