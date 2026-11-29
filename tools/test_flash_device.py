import pytest

from tools.flash_device import _reject_csv_metacharacters, build_nvs_csv


def test_clean_value_accepted():
    """A value with no metacharacters should pass without exiting."""
    _reject_csv_metacharacters("device-id", "dc-0042")
    _reject_csv_metacharacters("location-id", "retailer-123")
    _reject_csv_metacharacters("wifi-ssid", "StoreWiFi-2.4GHz")
    _reject_csv_metacharacters("wifi-password", "p@ssw0rd!~#$%^&*()_+-=:;<>?/")


@pytest.mark.parametrize("bad", ["Home,Network", 'pa"ss', "ssid\nfoo", "name\rbar"])
def test_metacharacter_rejected(bad):
    with pytest.raises(SystemExit):
        _reject_csv_metacharacters("wifi-ssid", bad)


@pytest.mark.parametrize("interval", [10, 60, 21600])
def test_ota_interval_written_as_nvs_uint32(interval):
    csv = build_nvs_csv("dc-test", "test-store", "00" * 32,
                        ota_interval_s=interval)
    assert f"ota_interval,data,u32,{interval}" in csv.splitlines()


def test_ota_interval_defaults_to_six_hours():
    csv = build_nvs_csv("dc-test", "test-store", "00" * 32)
    assert "ota_interval,data,u32,21600" in csv.splitlines()


def test_invert_direction_written_as_nvs_uint32():
    default_csv = build_nvs_csv("dc-test", "test-store", "00" * 32)
    assert "invert_dir,data,u32,0" in default_csv.splitlines()
    inverted_csv = build_nvs_csv("dc-test", "test-store", "00" * 32,
                                 invert_direction=True)
    assert "invert_dir,data,u32,1" in inverted_csv.splitlines()
