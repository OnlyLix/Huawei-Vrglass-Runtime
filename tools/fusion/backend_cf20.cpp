// Copyright 2026, Huawei XR Project.
// SPDX-License-Identifier: BSL-1.0
/*!
 * @file
 * @brief CF20 BLE GATT backend (WinRT): scan, connect, decode 20-byte
 *        notifications and publish raw reports to the fusion dispatcher.
 *
 * Protocol facts follow AntennaBaobao/CF20-Controller (MIT).
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#include <winrt/Windows.Devices.Bluetooth.Advertisement.h>
#include <winrt/Windows.Devices.Bluetooth.GenericAttributeProfile.h>
#include <winrt/Windows.Storage.Streams.h>

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "cf20_proto.h"
#include "fusion_backend.h"
#include "fusion_cache.h"

/* Dispatcher shared memory connect_req is bumped by the control centre's
 * "蓝牙连接" button to request pairing an unknown device; forget_req removes
 * the current/last archived device. Archived devices reconnect automatically. */

using namespace winrt;
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Bluetooth::Advertisement;
using namespace winrt::Windows::Devices::Bluetooth::GenericAttributeProfile;
using namespace winrt::Windows::Storage::Streams;

namespace {

std::string
lower_ascii(std::string s)
{
	for (char &c : s) {
		if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
	}
	return s;
}

struct scan_state
{
	std::mutex mutex;
	std::condition_variable cv;
	bool found = false;
	uint64_t address = 0;
	std::string name;
};

class cf20_backend : public fusion_backend
{
public:
	const char *
	name() const override
	{
		return "cf20";
	}

	uint32_t
	source() const override
	{
		return HWREXT_SOURCE_CF20_BLE;
	}

	void
	set_profile(const device_profile &pf) override
	{
		std::lock_guard<std::mutex> lk(match_mutex_);
		names_.clear();
		for (auto const &n : pf.match_names) {
			if (!n.empty()) names_.push_back(lower_ascii(n));
		}
		if (names_.empty()) {
			names_ = {"testmotion", "huawei controller", "huawei cf20", "cf20"};
		}
	}

	void
	run(const std::atomic<bool> &stop,
	    const std::function<void(const ext_raw_report &)> &publish) override
	{
		fprintf(stderr, "fusion: cf20 backend starting\n");
		fflush(stderr);
		init_apartment(apartment_type::multi_threaded);
		cache_path_ = fusion_default_cache_path();
		known_.clear();
		if (fusion_cache_load_ble_list(cache_path_, &known_)) {
			fprintf(stderr, "fusion: cf20 archive loaded (%u device(s)) from %s\n",
			        (unsigned)known_.size(), cache_path_.c_str());
			for (auto const &e : known_) {
				fprintf(stderr, "fusion: cf20 archive entry addr=%012llx name='%s'\n",
				        (unsigned long long)e.addr, e.name.c_str());
			}
		} else {
			fprintf(stderr, "fusion: cf20 archive empty; waiting for manual connect\n");
		}
		fflush(stderr);
		hwrx_ext_shm *shm = fusion_shm();
		last_connect_req_ = shm != nullptr ? shm->connect_req : 0u;
		last_forget_req_ = shm != nullptr ? shm->forget_req : 0u;
		uint64_t pair_until = 0;
		uint64_t pair_started = 0;

		while (!stop.load()) {
			uint32_t freq = shm != nullptr ? shm->forget_req : 0u;
			if (freq != last_forget_req_) {
				last_forget_req_ = freq;
				archive_remove(0, "idle delete request");
				pair_until = 0;
			}
			uint32_t req = shm != nullptr ? shm->connect_req : 0u;
			if (req != last_connect_req_) {
				last_connect_req_ = req;
				pair_until = GetTickCount64() + 15000;
				pair_started = GetTickCount64();
				fprintf(stderr, "fusion: cf20 connect requested (req=%u), scanning for a new device\n",
				        (unsigned)req);
				fflush(stderr);
			}
			bool pairing = pair_until != 0 && GetTickCount64() < pair_until;

			/* Archived device: try a direct reconnect first, then scan. */
			if (!pairing) {
				if (!known_.empty()) {
					fusion_ble_entry last = known_.back();
					if (try_addr(stop, last.addr, last.name.empty() ? "CF20" : last.name, publish)) {
						Sleep(600);
						continue;
					}
				}
				uint64_t addr = 0;
				std::string name;
				if (!scan_for_device(stop, known_, false, &addr, &name, 6000)) {
					if (!stop.load()) {
						fprintf(stderr, "fusion: cf20 no archived device nearby, waiting for connect request\n");
						fflush(stderr);
					}
					Sleep(500);
					continue;
				}
				fprintf(stderr, "fusion: cf20 found archived '%s' addr=%012llx\n", name.c_str(),
				        (unsigned long long)addr);
				fflush(stderr);
				try_addr(stop, addr, name, publish);
				Sleep(500);
				continue;
			}

			/* Manual "蓝牙连接": accept any CF20-name advertisement, connect and
			 * archive it so later runs reconnect automatically. */
			uint64_t addr = 0;
			std::string name;
			if (!scan_for_device(stop, known_, true, &addr, &name, 8000)) {
				if (!stop.load()) {
					fprintf(stderr, "fusion: cf20 connect request: no CF20 device found\n");
					fflush(stderr);
				}
				pair_until = 0;
				Sleep(500);
				continue;
			}
			bool known = is_known(addr);
			fprintf(stderr, "fusion: cf20 found '%s' addr=%012llx (%s)\n", name.c_str(),
			        (unsigned long long)addr, known ? "archived" : "new, pairing");
			fflush(stderr);
			bool got = try_addr(stop, addr, name, publish);
			if (got) {
				pair_until = 0;
				(void)pair_started;
			}
			Sleep(600);
		}
		uninit_apartment();
	}

private:
	bool
	name_matches(std::string const &name)
	{
		std::string n = lower_ascii(name);
		while (!n.empty() && (n.front() == ' ' || n.front() == '\t')) n.erase(n.begin());
		std::lock_guard<std::mutex> lk(match_mutex_);
		for (auto const &k : names_) {
			if (!k.empty() && n.rfind(k, 0) == 0) return true;
		}
		return false;
	}

	bool
	scan_for_device(const std::atomic<bool> &stop,
	                const std::vector<fusion_ble_entry> &known,
	                bool allow_unknown,
	                uint64_t *out_addr,
	                std::string *out_name,
	                int timeout_ms)
	{
		auto st = std::make_shared<scan_state>();
		BluetoothLEAdvertisementWatcher watcher;
		watcher.ScanningMode(BluetoothLEScanningMode::Active);
		winrt::guid svc_uuid(CF20_UUID_SERVICE);

		auto token = watcher.Received([this, st, svc_uuid, known, allow_unknown](
		                                      BluetoothLEAdvertisementWatcher const &,
		                                      BluetoothLEAdvertisementReceivedEventArgs const &args) {
			bool match = false;
			std::string name = to_string(args.Advertisement().LocalName());
			if (name_matches(name)) match = true;
			if (!match) {
				for (auto const &u : args.Advertisement().ServiceUuids()) {
					if (u == svc_uuid) {
						match = true;
						break;
					}
				}
			}
			if (!match) return;
			if (!allow_unknown) {
				bool archived = false;
				for (auto const &e : known) {
					if (e.addr == args.BluetoothAddress()) {
						archived = true;
						break;
					}
				}
				if (!archived) return; /* unknown device: needs manual pairing */
			}
			std::lock_guard<std::mutex> lk(st->mutex);
			if (!st->found) {
				st->found = true;
				st->address = args.BluetoothAddress();
				st->name = name.empty() ? "CF20" : name;
				st->cv.notify_all();
			}
		});
		watcher.Start();
		bool ok = false;
		{
			std::unique_lock<std::mutex> lk(st->mutex);
			ok = st->cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), [&] {
				return st->found || stop.load();
			});
			if (ok && st->found) {
				*out_addr = st->address;
				*out_name = st->name;
			} else {
				ok = false;
			}
		}
		try {
			watcher.Received(token);
			watcher.Stop();
		} catch (...) {
		}
		return ok;
	}

	bool
	is_known(uint64_t addr) const
	{
		for (auto const &e : known_) {
			if (e.addr == addr) return true;
		}
		return false;
	}

	/* Archive a device after a successful connection so later runs reconnect
	 * automatically ("连过一次就存档"). Idempotent; updates the advertised name. */
	void
	archive_device(uint64_t addr, const std::string &name)
	{
		if (addr == 0) return;
		bool changed = false;
		bool exists = false;
		for (auto &e : known_) {
			if (e.addr == addr) {
				exists = true;
				if (!name.empty() && e.name != name) {
					e.name = name;
					changed = true;
				}
				break;
			}
		}
		if (!exists) {
			fusion_ble_entry e;
			e.addr = addr;
			e.name = name;
			known_.push_back(e);
			changed = true;
		}
		if (!changed) return;
		if (fusion_cache_save_ble_list(cache_path_, known_)) {
			fprintf(stderr, "fusion: cf20 %s '%s' addr=%012llx (archive=%u)\n",
			        exists ? "archive updated" : "paired and archived", name.c_str(),
			        (unsigned long long)addr, (unsigned)known_.size());
		} else {
			fprintf(stderr, "fusion: cf20 archive save failed for addr=%012llx\n",
			        (unsigned long long)addr);
		}
		fflush(stderr);
	}

	/* Remove an archived device (addr == 0 removes the last archive entry).
	 * Persists the archive immediately. */
	bool
	archive_remove(uint64_t addr, const char *why)
	{
		bool removed = false;
		fusion_ble_entry gone;
		if (addr == 0) {
			if (!known_.empty()) {
				gone = known_.back();
				known_.pop_back();
				removed = true;
			}
		} else {
			for (auto it = known_.begin(); it != known_.end(); ++it) {
				if (it->addr == addr) {
					gone = *it;
					known_.erase(it);
					removed = true;
					break;
				}
			}
		}
		if (!removed) {
			fprintf(stderr, "fusion: cf20 forget requested but archive is empty (%s)\n", why);
			fflush(stderr);
			return false;
		}
		fusion_cache_save_ble_list(cache_path_, known_);
		fprintf(stderr, "fusion: cf20 forgot '%s' addr=%012llx archive=%u (%s)\n",
		        gone.name.c_str(), (unsigned long long)gone.addr, (unsigned)known_.size(), why);
		fflush(stderr);
		return true;
	}

	bool
	try_addr(const std::atomic<bool> &stop, uint64_t addr, const std::string &name,
	         const std::function<void(const ext_raw_report &)> &publish)
	{
		BluetoothLEDevice dev{nullptr};
		try {
			dev = BluetoothLEDevice::FromBluetoothAddressAsync(addr).get();
		} catch (...) {
			dev = nullptr;
		}
		if (!dev) {
			return false;
		}
		bool got = false;
		try {
			got = run_session(stop, dev, name, publish);
		} catch (hresult_error const &e) {
			fprintf(stderr, "fusion: cf20 winrt error hr=0x%08x\n", (unsigned)e.code().value);
			fflush(stderr);
		} catch (...) {
			fprintf(stderr, "fusion: cf20 unknown error\n");
			fflush(stderr);
		}
		try {
			dev.Close();
		} catch (...) {
		}
		return got;
	}

	void
	publish_disconnected(const std::function<void(const ext_raw_report &)> &publish)
	{
		ext_raw_report raw;
		raw.connected = false;
		raw.source = HWREXT_SOURCE_CF20_BLE;
		raw.id = "cf20";
		raw.name = "CF20";
		publish(raw);
	}

	bool
	run_session(const std::atomic<bool> &stop,
	            BluetoothLEDevice const &dev,
	            std::string const &name,
	            const std::function<void(const ext_raw_report &)> &publish)
	{
		winrt::guid svc_uuid(CF20_UUID_SERVICE);
		winrt::guid ch_uuid(CF20_UUID_NOTIFY);
		winrt::guid battery_svc_uuid("0000180f-0000-1000-8000-00805f9b34fb");
		winrt::guid battery_chr_uuid("00002a19-0000-1000-8000-00805f9b34fb");
		GattDeviceService svc{nullptr};
		GattCharacteristic chr{nullptr};
		GattDeviceService battery_svc{nullptr};
		GattCharacteristic battery_chr{nullptr};

		auto services_res = dev.GetGattServicesAsync(BluetoothCacheMode::Uncached).get();
		if (services_res.Status() != GattCommunicationStatus::Success) {
			fprintf(stderr, "fusion: cf20 GetGattServices failed status=%d\n",
			        (int)services_res.Status());
			return false;
		}
		for (auto const &s : services_res.Services()) {
			fprintf(stderr, "fusion: cf20 gatt service %s\n",
			        winrt::to_string(winrt::to_hstring(s.Uuid())).c_str());
			try {
				auto sc_res = s.GetCharacteristicsAsync(BluetoothCacheMode::Uncached).get();
				if (sc_res.Status() == GattCommunicationStatus::Success) {
					for (auto const &sc : sc_res.Characteristics()) {
						fprintf(stderr, "fusion: cf20 gatt   char %s props=0x%x\n",
						        winrt::to_string(winrt::to_hstring(sc.Uuid())).c_str(),
						        (unsigned)sc.CharacteristicProperties());
					}
				}
			} catch (...) {
			}
			if (s.Uuid() == svc_uuid) {
				svc = s;
			}
			if (s.Uuid() == battery_svc_uuid) {
				battery_svc = s;
			}
		}
		if (!svc) {
			fprintf(stderr, "fusion: cf20 service not found\n");
			return false;
		}
		auto chars_res = svc.GetCharacteristicsAsync(BluetoothCacheMode::Uncached).get();
		if (chars_res.Status() != GattCommunicationStatus::Success) {
			fprintf(stderr, "fusion: cf20 GetCharacteristics failed status=%d\n",
			        (int)chars_res.Status());
			return false;
		}
		for (auto const &c : chars_res.Characteristics()) {
			if (c.Uuid() == ch_uuid) {
				chr = c;
				break;
			}
		}
		if (!chr) {
			fprintf(stderr, "fusion: cf20 notify characteristic not found\n");
			return false;
		}
		auto cccd = chr.WriteClientCharacteristicConfigurationDescriptorAsync(
		                GattClientCharacteristicConfigurationDescriptorValue::Notify)
		                .get();
		if (cccd != GattCommunicationStatus::Success) {
			fprintf(stderr, "fusion: cf20 enabling notifications failed status=%d\n", (int)cccd);
			return false;
		}
		bool ever_connected = true;

		std::mutex mutex;
		cf20_report latest{};
		bool have_report = false;
		uint64_t packets = 0;
		std::atomic<uint64_t> last_rx_ms{GetTickCount64()};
		std::atomic<int32_t> battery_percent{-1};
		winrt::event_token battery_token{};

		if (battery_svc) {
			try {
				auto bchars = battery_svc.GetCharacteristicsAsync(BluetoothCacheMode::Uncached).get();
				if (bchars.Status() == GattCommunicationStatus::Success) {
					for (auto const &bc : bchars.Characteristics()) {
						if (bc.Uuid() == battery_chr_uuid) battery_chr = bc;
					}
				}
			} catch (...) {
			}
		}
		if (battery_chr) {
			try {
				auto bread = battery_chr.ReadValueAsync(BluetoothCacheMode::Uncached).get();
				if (bread.Status() == GattCommunicationStatus::Success && bread.Value().Length() >= 1) {
					battery_percent.store(DataReader::FromBuffer(bread.Value()).ReadByte());
				}
			} catch (...) {
			}
			try {
				battery_token = battery_chr.ValueChanged(
				    [&](GattCharacteristic const &, GattValueChangedEventArgs const &args) {
					    try {
						    auto buf = args.CharacteristicValue();
						    if (buf.Length() >= 1) battery_percent.store(DataReader::FromBuffer(buf).ReadByte());
					    } catch (...) {
					    }
				    });
				(void)battery_chr.WriteClientCharacteristicConfigurationDescriptorAsync(
				    GattClientCharacteristicConfigurationDescriptorValue::Notify).get();
			} catch (...) {
			}
		}
		fprintf(stderr, "fusion: cf20 battery %s\n",
		        battery_chr ? "standard service found" : "unsupported/not found");
		fflush(stderr);

		auto token = chr.ValueChanged([&](GattCharacteristic const &, GattValueChangedEventArgs const &args) {
			try {
				auto buf = args.CharacteristicValue();
				uint32_t len = buf.Length();
				if (len != CF20_PKT_LEN) return;
				uint8_t bytes[CF20_PKT_LEN];
				DataReader reader = DataReader::FromBuffer(buf);
				reader.ReadBytes(array_view<uint8_t>(bytes, bytes + CF20_PKT_LEN));
				cf20_report rep;
				if (!cf20_decode(bytes, (int)len, &rep)) return;
				{
					std::lock_guard<std::mutex> lk(mutex);
					latest = rep;
					have_report = true;
					packets++;
					last_rx_ms.store(GetTickCount64());
				}
			} catch (...) {
			}
		});

		fprintf(stderr, "fusion: cf20 connected '%s'\n", name.c_str());
		fflush(stderr);
		archive_device(dev.BluetoothAddress(), name);

		hwrx_ext_shm *shm = fusion_shm();
		bool diag = GetEnvironmentVariableA("HWRX_CF20_DIAG", nullptr, 0) > 0;
		uint8_t last_diag_buttons = 0xff;
		uint8_t last_diag_tx = 0xff, last_diag_ty = 0xff;
		int last_diag_touch = -1;
		uint64_t last_touch_log_ms = 0;
		uint64_t last_quat_log_ms = 0;
		int log_ctr = 0;
		uint64_t last_packet_count = 0;
		while (!stop.load()) {
			uint32_t freq = shm != nullptr ? shm->forget_req : 0u;
			if (freq != last_forget_req_) {
				last_forget_req_ = freq;
				fprintf(stderr, "fusion: cf20 forget requested while connected, disconnecting\n");
				fflush(stderr);
				archive_remove(dev.BluetoothAddress(), "connected delete request");
				break;
			}
			uint64_t now = GetTickCount64();
			uint64_t rx = last_rx_ms.load();
			uint64_t age = (now >= rx) ? (now - rx) : 0;

			cf20_report rep{};
			bool have = false;
			uint64_t pkt = 0;
			{
				std::lock_guard<std::mutex> lk(mutex);
				if (have_report) {
					rep = latest;
					have = true;
					pkt = packets;
				}
			}

			ext_raw_report raw;
			raw.source = HWREXT_SOURCE_CF20_BLE;
			raw.id = "cf20";
			raw.name = name;
			raw.connected = have && age <= 2500;
			raw.battery_percent = battery_percent.load();
			if (have) {
				raw.buttons = rep.buttons;
				raw.trigger = (rep.buttons & CF20_BTN_TRIGGER) ? 1.0f : 0.0f;
				raw.touching = rep.touching != 0;
				raw.pad[0] = rep.pad[0];
				raw.pad[1] = rep.pad[1];
				raw.quat_valid = rep.quat_valid != 0;
				cf20_steam_axes_xyzw(rep.q_wxyz, raw.quat_xyzw);
				raw.packet_count = (uint32_t)pkt; // raw counter for diagnostics
			}
			publish(raw);

			if (diag && have) {
				uint64_t now_diag = GetTickCount64();
				bool btn_chg = rep.buttons != last_diag_buttons;
				bool touch_chg = rep.touch_raw[0] != last_diag_tx ||
				                 rep.touch_raw[1] != last_diag_ty ||
				                 (int)rep.touching != last_diag_touch;
				if (btn_chg || (touch_chg && now_diag - last_touch_log_ms >= 40)) {
					fprintf(stderr,
					        "fusion: cf20 diag btn=0x%02x touch_raw=(%u,%u) touch=%d pad=(%.2f,%.2f) qvalid=%d\n",
					        (unsigned)rep.buttons, (unsigned)rep.touch_raw[0],
					        (unsigned)rep.touch_raw[1], rep.touching, rep.pad[0], rep.pad[1],
					        rep.quat_valid);
					fflush(stderr);
					last_diag_buttons = rep.buttons;
					last_diag_tx = rep.touch_raw[0];
					last_diag_ty = rep.touch_raw[1];
					last_diag_touch = rep.touching;
					last_touch_log_ms = now_diag;
				}
				if (now_diag - last_quat_log_ms >= 150) {
					fprintf(stderr,
					        "fusion: cf20 diag quat w=%.3f x=%.3f y=%.3f z=%.3f qvalid=%d\n",
					        rep.q_wxyz[0], rep.q_wxyz[1], rep.q_wxyz[2], rep.q_wxyz[3],
					        rep.quat_valid);
					fflush(stderr);
					last_quat_log_ms = now_diag;
				}
			}
			if (pkt != last_packet_count) {
				last_packet_count = pkt;
				if (log_ctr < 3) {
					log_ctr++;
					fprintf(stderr, "fusion: cf20 rx=%llu buttons=0x%02x qvalid=%d\n",
					        (unsigned long long)pkt, (unsigned)rep.buttons, rep.quat_valid);
					fflush(stderr);
				}
			}
			if (have && age > 12000) {
				fprintf(stderr, "fusion: cf20 link watchdog timeout (%llu ms), reconnecting\n",
				        (unsigned long long)age);
				fflush(stderr);
				break;
			}
			Sleep(8);
		}
		try {
			chr.ValueChanged(token);
		} catch (...) {
		}
		if (battery_chr) {
			try {
				battery_chr.ValueChanged(battery_token);
			} catch (...) {
			}
		}
		publish_disconnected(publish);
		return ever_connected;
	}

	std::mutex match_mutex_;
	std::vector<std::string> names_;
	std::string cache_path_;
	std::vector<fusion_ble_entry> known_;
	uint32_t last_connect_req_ = 0;
	uint32_t last_forget_req_ = 0;
};

} // namespace

std::unique_ptr<fusion_backend>
make_cf20_backend(void)
{
	return std::make_unique<cf20_backend>();
}