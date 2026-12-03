/*
 * \brief  Access-point selector
 * \author Norman Feske
 * \date   2023-11-06
 */

/*
 * Copyright (C) 2023 Genode Labs GmbH
 *
 * This file is part of the Genode OS framework, which is distributed
 * under the terms of the GNU Affero General Public License version 3.
 */

#ifndef _VIEW__AP_SELECTOR_WIDGET_H_
#define _VIEW__AP_SELECTOR_WIDGET_H_

/* local includes */
#include <types.h>
#include <model/wifi_connection.h>
#include <model/wpa_passphrase.h>
#include <view/dialog.h>

namespace Sculpt { struct Ap_selector_widget; }


struct Sculpt::Ap_selector_widget : Widget<Vbox>
{
	Access_points        const &_access_points;
	Wifi_connection      const &_wifi_connection;
	Blind_wpa_passphrase const &_wpa_passphrase;

	struct Action : Interface
	{
		virtual void wifi_connect() = 0;
		virtual void wifi_select(Access_point::Bssid const &) = 0;
		virtual void wifi_deselect() = 0;
	};

	/* limit view to highest-quality access points */
	unsigned _max_visible_aps = 40;

	Hosted<Vbox, Action_button> _connect { Id { "Connect" } };

	struct Item : Widget<Hbox>
	{
		struct Attr { bool selected; };

		void view(Scope<Hbox> &s, Access_point const &ap, Attr attr) const
		{
			bool const hovered = s.hovered();

			s.sub_scope<Left_floating_hbox>([&] (Scope<Hbox, Left_floating_hbox> &s) {
				s.sub_scope<Icon>("radio", Icon::Attr { .hovered  = hovered,
				                                        .selected = attr.selected });
				if (ap.decoded_ssid.valid())
					s.sub_scope<Label>(String<20>(" ", ap.decoded_ssid));
				else
					s.sub_scope<Label>(String<20>(" ", ap.ssid));

				s.sub_scope<Annotation>((ap.protection == Access_point::WPA_PSK)
				                        ? " (WPA) " : " ");
			});

			s.sub_scope<Float>([&] (Scope<Hbox, Float> &s) {
				s.attribute("east", "yes");
				s.sub_scope<Label>(String<8>(ap.quality, "%"));
			});
		}
	};

	/*
	 * \return true if at least one access point fulfils the condition 'cond_fn'
	 */
	bool _for_each_ap(auto const &cond_fn) const
	{
		bool result = false;
		_access_points.for_each([&] (Access_point const &ap) {
			result |= cond_fn(ap); });
		return result;
	}

	bool _ap_visible(Access_point::Bssid const bssid) const
	{
		unsigned count = 0;
		return _for_each_ap([&] (Access_point const &ap) {
			return (count++ < _max_visible_aps) && (bssid == ap.bssid); });
	}

	void _with_ap(Access_point::Bssid const &bssid, auto const &fn) const
	{
		bool done = false;
		_access_points.for_each([&] (Access_point const &ap) {
			if (!done && (ap.bssid == bssid)) {
				fn(ap);
				done = true; } });
	}

	Ap_selector_widget(Access_points        const &aps,
	                   Wifi_connection      const &wifi_connection,
	                   Blind_wpa_passphrase const &wpa_passphrase)
	:
		_access_points(aps), _wifi_connection(wifi_connection),
		_wpa_passphrase(wpa_passphrase)
	{ }

	struct State { bool unfolded; Access_point::Bssid selected; };

	void view(Scope<Vbox> &s, State const state) const
	{
		Access_point::Bssid focused_bssid { };

		/*
		 * Show currently active access point
		 */
		if (_wifi_connection.connecting() || _wifi_connection.connected())
			_with_ap(_wifi_connection.bssid, [&] (Access_point const &ap) {
				focused_bssid = ap.bssid; });

		if (state.selected.length() > 1)
			focused_bssid = state.selected;

		auto view_ap = [&] (Access_point const &ap)
		{
			Hosted<Vbox, Item> item { Id { ap.bssid } };
			s.widget(item, ap, Item::Attr { .selected = (ap.bssid == focused_bssid) });
		};

		/*
		 * Ensure showing the focused AP even if currently absent from the
		 * list. If present, show the focused AP at its regular list position.
		 */
		if (!_ap_visible(focused_bssid))
			_with_ap(focused_bssid, [&] (Access_point const &ap) {
				view_ap(ap); });

		unsigned count = 0;
		_access_points.for_each([&] (Access_point const &ap) {

			if (count++ >= _max_visible_aps)
				return;

			if (ap.bssid != focused_bssid && !state.unfolded)
				return;

			view_ap(ap);
		});

		/*
		 * Present authentication dialog if needed
		 */
		_with_ap(state.selected, [&] (Access_point const &ap) {

			if (!ap.wpa_protected())
				return;

			if (_wifi_connection.ssid == ap.ssid)
				if (_wifi_connection.connecting() || _wifi_connection.connected())
					return;

			s.sub_scope<Label>(_wifi_connection.auth_failure
			                   ? "Enter passphrase (auth failure):"
			                   : "Enter passphrase:");

			s.sub_scope<Frame>([&] (Scope<Vbox, Frame> &s) {
				s.sub_scope<Float>([&] (Scope<Vbox, Frame, Float> &s) {
					s.attribute("west", "yes");
					String<3*64> const passphrase(" ", _wpa_passphrase);
					s.sub_scope<Label>(passphrase, [&] (auto &s) {
						s.attribute("font", "title/regular");
						s.sub_node("cursor", [&] {
							s.attribute("at", passphrase.length() - 1); });
					});
				});
			});

			if (_wpa_passphrase.suitable_for_connect())
				s.widget(_connect);
		});

		if (_wifi_connection.connecting()) s.sub_scope<Label>("connecting");
		if (_wifi_connection.connected())  s.sub_scope<Label>("associated");

		/*
		 * Present motivational message until we get the first 'accesspoints'
		 * report.
		 */
		if (count == 0)
			s.sub_scope<Label>("Scanning...");
	}

	bool need_keyboard_focus_for_passphrase(Access_point::Bssid const selected) const
	{
		if (_wifi_connection.state == Wifi_connection::CONNECTED
		 || _wifi_connection.state == Wifi_connection::CONNECTING)
			return false;

		return _for_each_ap([&] (Access_point const &ap) {
			return (selected == ap.bssid) && ap.wpa_protected(); });
	}

	void click(Clicked_at const &at, State const &state, Action &action)
	{
		Id const ap_id = at.matching_id<Vbox, Item>();

		if (ap_id.valid()) {

			if (!state.unfolded) {
				action.wifi_deselect();

			} else {

				action.wifi_select(ap_id);

				auto selected_ap_unprotected = [&] {
					return _for_each_ap([&] (Access_point const &ap) {
						return (ap_id.value == ap.bssid) && ap.unprotected(); }); };

				/* immediately connect to unprotected access point when selected */
				if (selected_ap_unprotected())
					action.wifi_connect();
			}
		}

		_connect.propagate(at, [&] { action.wifi_connect(); });
	}
};

#endif /* _VIEW__AP_SELECTOR_WIDGET_H_ */
