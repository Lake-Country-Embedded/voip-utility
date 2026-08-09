import json

import pytest

from voip_utility import SipAccount, TlsConfig, VoipConfig


def test_account_to_dict_omits_unset_optionals():
    acc = SipAccount(id="alice", username="1001", server="pbx", password="secret")
    d = acc.to_dict()
    assert d["id"] == "alice"
    assert d["username"] == "1001"
    assert d["server"] == "pbx"
    assert d["port"] == 5060
    assert d["transport"] == "udp"
    assert d["enabled"] is True
    # Unset optionals are omitted; register omitted when True.
    for k in ("realm", "display_name", "proxy", "auth_id", "use_sips", "register"):
        assert k not in d


def test_account_register_false_emitted():
    acc = SipAccount(id="pa", username="pa", server="127.0.0.1", register=False)
    assert acc.to_dict()["register"] is False


def test_account_ringcentral_style_fields():
    acc = SipAccount(
        id="rc", username="16512097383", server="sip.ringcentral.com",
        transport="tls", proxy="sip:sip10.ringcentral.com:5096;transport=tls",
        auth_id="804658637037", use_sips=False,
    )
    d = acc.to_dict()
    assert d["transport"] == "tls"
    assert d["proxy"].startswith("sip:sip10")
    assert d["auth_id"] == "804658637037"
    assert d["use_sips"] is False


def test_invalid_transport_and_srtp():
    with pytest.raises(ValueError):
        SipAccount(id="a", username="1", server="s", transport="wss")
    with pytest.raises(ValueError):
        SipAccount(id="a", username="1", server="s", srtp="always")


def test_config_to_json_roundtrips():
    cfg = VoipConfig(
        accounts=[SipAccount(id="a", username="1", server="s")],
        tls=TlsConfig(ca_file="/ca.crt", verify_server=True),
        log_level="debug",
    )
    parsed = json.loads(cfg.to_json())
    assert parsed["accounts"][0]["id"] == "a"
    assert parsed["tls"]["ca_file"] == "/ca.crt"
    assert parsed["tls"]["verify_server"] is True
    assert parsed["log_level"] == "debug"


def test_too_many_accounts_rejected():
    cfg = VoipConfig(accounts=[
        SipAccount(id=f"a{i}", username=str(i), server="s") for i in range(9)
    ])
    with pytest.raises(ValueError, match="at most 8"):
        cfg.to_dict()


def test_duplicate_ids_rejected():
    cfg = VoipConfig(accounts=[
        SipAccount(id="x", username="1", server="s"),
        SipAccount(id="x", username="2", server="s"),
    ])
    with pytest.raises(ValueError, match="duplicate"):
        cfg.to_dict()


def test_account_lookup():
    cfg = VoipConfig(accounts=[SipAccount(id="x", username="1", server="s")])
    assert cfg.account("x").username == "1"
    with pytest.raises(KeyError):
        cfg.account("nope")


ENV = {
    "sip_servers": {
        "primary": {"host": "192.168.10.10", "port": 5060, "tls_port": 5061},
    },
    "sip_accounts": {
        "tester_accounts": [
            {"id": "ext6010", "username": "6010", "password": "123456",
             "server": "primary", "transport": "udp"},
            {"id": "ext6070", "username": "6070", "password": "123456",
             "server": "primary", "transport": "tls", "srtp": "mandatory"},
        ],
    },
    "tls": {
        "ca_file": "scripts/keys/ca.crt",
        "host_cert_file": "scripts/keys/host.crt",
        "host_key_file": "scripts/keys/host.key",
        "verify_server": True,
    },
}


def test_from_env_json_resolves_servers_and_ports():
    cfg = VoipConfig.from_env_json(ENV, repo_root="/repo")
    udp = cfg.account("ext6010")
    tls = cfg.account("ext6070")
    assert udp.server == "192.168.10.10"
    assert udp.port == 5060
    assert tls.port == 5061
    assert tls.transport == "tls"
    assert tls.srtp == "mandatory"
    assert cfg.tls.ca_file == "/repo/scripts/keys/ca.crt"
    assert cfg.tls.verify_server is True


def test_from_env_json_include_filter():
    cfg = VoipConfig.from_env_json(ENV, include=["ext6010"])
    assert [a.id for a in cfg.accounts] == ["ext6010"]
