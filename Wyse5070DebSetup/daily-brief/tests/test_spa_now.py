import spa_now

OK = {"sensor.spa_ph": "7.99", "sensor.spa_ph_level": "green", "sensor.spa_ph_all": "7.99",
      "sensor.spa_orp": "640", "sensor.spa_chlorine_level": "yellow", "sensor.spa_orp_all": "641"}


def test_value_and_colour():
    assert spa_now.reading_lines(OK) == ["pH 7.99 = green", "chlorine (ORP) 640 mV = yellow"]


def test_held_value_while_monitor_offline_is_not_current():
    lines = spa_now.reading_lines({**OK, "sensor.spa_ph_all": "unavailable"})
    assert lines[0] == "pH = no current reading"


def test_ha_down_says_no_reading(monkeypatch):
    def down():
        raise OSError("refused")
    monkeypatch.setattr(spa_now, "fetch", down)
    assert spa_now.brief_text().count("no current reading") == 2
