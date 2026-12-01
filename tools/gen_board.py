#!/usr/bin/env python3
"""Engendre board_pins.h depuis une declaration de carte, et son fragment sdkconfig.

    python3 tools/gen_board.py boards/isno-super.json build/board/board_pins.h
    python3 tools/gen_board.py --sdkconfig boards/isno-super.json build/board.sdkconfig

Le fragment porte ce que la memoire de la carte decide (budgets reseau, voir
NET_BUDGET_INTERNAL_RAM) ; CMakeLists.txt l'ajoute a sdkconfig.defaults avant project().

Meme format de declaration que isno-launcher et OpenRFTest : les broches, les
radios et, par radio, la plage autorisee. Le firmware LIT ces valeurs, il n'en
connait aucune. Appele par CMake a la configuration ; rien d'engendre n'est
commis.

La radio PRIMAIRE est la 868 (Profalux emet a 868,425 MHz, voir PROFALUX_FREQ_HZ) :
c'est elle que portent les macros CC1101_PIN_* / CC1101_BAND_* historiques, et c'est
l'index 0. Mais TOUTES les radios declarees par la carte sont emises, dans la table
CC1101_RADIO_TABLE_INIT (voir cc1101.c), pour qu'une carte bi-bande comme la Super
pilote aussi sa radio 433. Le firmware ne retient plus une radio en jetant les autres :
il lit la declaration entiere.

Les noms de macros sont ceux QUE LE CODE d'OpenProfalux lit deja
(CC1101_PIN_*, LED_*, BTN_PIN_DEBUG_*), pas ceux d'OpenRFTest : chaque firmware
garde son vocabulaire, seul le format de la declaration est partage.
"""
import json
import os
import sys


def pick_radio(d):
    """La radio 868 si la carte en a une, sinon la premiere declaree."""
    radios = d["radios"]
    for r in radios:
        if str(r.get("band")) == "868":
            return r
    return radios[0]


# Sens de l'horloge RMII, lu du JSON (jamais en dur dans le C). "out" : l'ESP32
# genere l'horloge 50 MHz et la sort (cartes Olimex POE). "ext_in" : horloge
# fournie par un oscillateur externe (ESP32-GATEWAY/EVB).
_ETH_CLK_MODE = {"out": "EMAC_CLK_OUT", "ext_in": "EMAC_CLK_EXT_IN"}
# PHY reconnus. "openeth" : le MAC OpenCores que QEMU emule, pour la carte de simulation
# (firmware/test/qemu), jamais une carte reelle.
ETH_PHY_OPENETH = "openeth"
_ETH_PHYS = ("LAN8720", ETH_PHY_OPENETH)


def ethernet_lines(d):
    """Bloc Ethernet filaire, present seulement si la carte declare "ethernet".
    Le code ne lit ces valeurs que sous la garde BOARD_HAS_ETHERNET."""
    eth = d.get("ethernet")
    if not eth:
        return ["", "#define BOARD_HAS_ETHERNET   0"]
    phy = str(eth.get("phy", "LAN8720"))
    if phy not in _ETH_PHYS:
        raise SystemExit("ethernet.phy %r inconnu dans %s (attendu %s)" % (phy, d["id"], "|".join(_ETH_PHYS)))
    if phy == ETH_PHY_OPENETH:
        # MAC emule par QEMU : ni broches, ni horloge, ni alimentation de PHY
        return [
            "",
            "/* Ethernet EMULE par QEMU (carte de simulation %s), pas de broche. */" % d["id"],
            "#define BOARD_HAS_ETHERNET   1",
            "#define ETH_IS_OPENETH       1",
            '#define ETH_PHY_MODEL        "%s"' % phy,
        ]
    mode = str(eth.get("clk_mode", "out"))
    if mode not in _ETH_CLK_MODE:
        raise SystemExit("ethernet.clk_mode %r inconnu dans %s (attendu out|ext_in)" % (mode, d["id"]))
    return [
        "",
        "/* Ethernet filaire (voir boards/%s.json). BOARD_HAS_ETHERNET garde le code reseau. */" % d["id"],
        "#define BOARD_HAS_ETHERNET   1",
        "#define ETH_IS_OPENETH       0",
        '#define ETH_PHY_MODEL        "%s"' % phy,
        "#define ETH_MDC_GPIO         %d" % int(eth.get("mdc", 23)),
        "#define ETH_MDIO_GPIO        %d" % int(eth.get("mdio", 18)),
        "#define ETH_PHY_POWER_GPIO   %d" % int(eth.get("phy_power", -1)),
        "#define ETH_PHY_ADDR         %d" % int(eth.get("phy_addr", 0)),
        "#define ETH_CLK_GPIO         %d" % int(eth.get("clk_gpio", 0)),
        "/* Sens de l'horloge RMII : la POE n'a pas d'oscillateur externe, l'ESP32 la SORT. */",
        "#define ETH_CLK_MODE         %s" % _ETH_CLK_MODE[mode],
    ]


def init_gpio_lines(d):
    """Broches menees a un niveau fixe au tout debut de cc1101_init, AVANT le SPI :
    alimentation de la radio, selection de bande, CS des peripheriques du bus partage
    tenus hauts. Present seulement si la carte declare "init_gpio" ; le code ne les
    pilote que sous la garde BOARD_HAS_INIT_GPIO (la Super n'en declare aucune)."""
    gpios = d.get("init_gpio")
    if not gpios:
        return ["", "#define BOARD_HAS_INIT_GPIO  0"]
    rows = [(int(g["pin"]), 1 if int(g["level"]) else 0, str(g.get("note", ""))) for g in gpios]
    L = [
        "",
        "/* GPIO menes a un niveau fixe au tout debut de cc1101_init (voir boards/%s.json) :" % d["id"],
        " * alimentation radio, selection de bande, CS des peripheriques du SPI partage.",
    ]
    L += [" *   GPIO%-3d = %d%s" % (p, l, ("  (%s)" % n) if n else "") for p, l, n in rows]
    L += [
        " * Lu seulement sous BOARD_HAS_INIT_GPIO. */",
        "#define BOARD_HAS_INIT_GPIO   1",
        "#define BOARD_INIT_GPIO_COUNT %d" % len(rows),
        "#define BOARD_INIT_GPIO { \\",
    ]
    L += ["  { %d, %d }%s \\" % (p, l, "," if i + 1 < len(rows) else "") for i, (p, l, n) in enumerate(rows)]
    L += ["}"]
    return L


def radio_table_lines(d, primary, bands):
    """Table de TOUTES les radios declarees, la primaire (868) en index 0.
    Chaque entree : {bande, CS, GDO0, GDO2, bande basse kHz, bande haute kHz, porteuse kHz}.
    La bande est l'etiquette declaree ("868", "433") : l'UI s'en sert pour nommer chaque
    radio sans la deviner. cc1101.c lit la table pour piloter plusieurs radios sur le bus
    SPI partage."""
    radios = d["radios"]
    ordered = [primary] + [r for r in radios if r is not primary]
    rows = []
    for r in ordered:
        band = str(r.get("band"))
        if band not in bands:
            raise SystemExit("radio %s sans plage declaree dans %s" % (band, d["id"]))
        b = bands[band]
        p = r["pins"]
        rows.append("  { \"%s\", %d, %d, %d, %d, %d, %d }" % (
            band, p["cs"], p["gdo0"], p["gdo2"], b["low"], b["high"], int(b.get("carrier_khz", 0))))
    L = [
        "/* Toutes les radios declarees par la carte (index 0 = primaire 868). */",
        "#define CC1101_COUNT         %d" % len(ordered),
        "/* {bande, CS, GDO0, GDO2, bande_basse_kHz, bande_haute_kHz, porteuse_kHz} par radio. */",
        "#define CC1101_RADIO_TABLE_INIT { \\",
    ]
    L += [row + (", \\" if i + 1 < len(rows) else " \\") for i, row in enumerate(rows)]
    L += ["}"]
    return L


# Frequence du bus SPI du CC1101. Mesure du 2026-11-29 (docs/MESURES-RF.md) : a 6 MHz demandes
# (5,71 MHz reels sur l'ESP32), une ecriture EN RAFALE (file d'emission, PATABLE) sort avec environ
# deux octets sur trois decales d'un bit, sur un montage a fils comme sur le circuit de la Super ;
# juste de 1 a 5 MHz. Les registres, relus apres ecriture, ne le montrent pas, et la file ne se
# relit pas : rien ne signale le defaut. Le bus ne transporte que des reglages et de courtes
# trames, la vitesse n'apporte rien : 1 MHz quand la carte ne declare rien. Une carte qui declare
# plus (spi_freq_hz dans son fichier) le fait sur sa propre mesure, a noter dans son _comment.
SPI_FREQ_DEFAULT_HZ = 1_000_000

# Ce que la puce radio sait emettre (boards/chips/cc1101.json). Une carte de region "chip" n'ecrit pas ses bornes :
# elle prend celles de la puce (OpenProfalux ne regle pas ce que la loi de chaque pays permet). Les autres declarent
# les leurs, jamais au-dela de la puce (ui/scripts/gen-catalog.ts le refuse).
REGION_CHIP = "chip"
CHIP_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "boards", "chips", "cc1101.json")

def chip():
    with open(CHIP_FILE) as f:
        return json.load(f)

def allowed_bands(d):
    bands = {}
    chip_bands = None
    for b in d.get("bands_allowed_khz", []):
        b = dict(b)
        if d.get("region") == REGION_CHIP:
            if chip_bands is None:
                chip_bands = chip()["bands_khz"]
            r = chip_bands.get(str(b["radio"]))
            if r is None:
                raise SystemExit("radio %s inconnue de la puce (%s)" % (b["radio"], CHIP_FILE))
            b["low"], b["high"] = r["low"], r["high"]
        bands[str(b["radio"])] = b
    return bands

def header(d):
    ui = d.get("ui", {})
    radio = pick_radio(d)
    pins = radio["pins"]
    bands = allowed_bands(d)
    band = str(radio.get("band"))
    if band not in bands:
        raise SystemExit("radio %s sans plage declaree dans %s" % (band, d["id"]))
    b = bands[band]
    # SPI2_HOST existe sur l'ESP32 comme sur l'ESP32-S3 ; VSPI/HSPI_HOST ont
    # disparu sur le S3. Un seul hote, valable partout, evite le #if par puce.
    freq = int(d.get("spi_freq_hz", SPI_FREQ_DEFAULT_HZ))
    ws2812 = 1 if ui.get("led_ws2812", False) else 0
    L = [
        "/* ENGENDRE par tools/gen_board.py depuis boards/%s.json. Ne pas modifier. */" % d["id"],
        "#ifndef OPENPROFALUX_BOARD_PINS_H",
        "#define OPENPROFALUX_BOARD_PINS_H",
        "",
        '#define TARGET_NAME          "%s"' % d["id"],
        '#define BOARD_NAME           "%s"' % d.get("name", d["id"]),
        "",
        "/* Radio CC1101 (%s MHz) sur le bus SPI de la carte. */" % band,
        "#define CC1101_SPI_HOST      SPI2_HOST",
        "#define CC1101_PIN_SCK       %d" % pins["sck"],
        "#define CC1101_PIN_MISO      %d" % pins["miso"],
        "#define CC1101_PIN_MOSI      %d" % pins["mosi"],
        "#define CC1101_PIN_CS        %d" % pins["cs"],
        "#define CC1101_PIN_GDO0      %d" % pins["gdo0"],
        "#define CC1101_PIN_GDO2      %d" % pins["gdo2"],
        "#define CC1101_SPI_FREQ_HZ   %d" % freq,
        "/* Quartz de la puce (boards/chips/cc1101.json) : frequence, deviation et debit se calculent depuis lui. */",
        "#define CC1101_XOSC_KHZ      %d" % chip()["xosc_khz"],
        "",
        "/* Plage autorisee de la radio PRIMAIRE (868), bornes incluses (kHz). */",
        "#define CC1101_BAND_LOW_KHZ  %d" % b["low"],
        "#define CC1101_BAND_HIGH_KHZ %d" % b["high"],
        "#define CC1101_MAX_DBM       %d" % b.get("max_dbm", 10),
        "",
    ]
    L += radio_table_lines(d, radio, bands)
    L += [
        "",
        "/* Interface. Les boutons de debogage restent desactives : tout passe par MQTT/HA. */",
        "#define LED_PIN              %d" % ui.get("led", -1),
        "#define LED_ACTIVE_HIGH      %d" % (1 if ui.get("led_active_high", True) else 0),
        "#define LED_IS_WS2812        %d" % ws2812,
        "#define BTN_PIN_DEBUG_UP     -1",
        "#define BTN_PIN_DEBUG_STOP   -1",
        "#define BTN_PIN_DEBUG_DOWN   -1",
    ]
    L += ethernet_lines(d)
    L += init_gpio_lines(d)
    L += ["", "#endif"]
    return "\n".join(L) + "\n"


# ── Budgets memoire, deduits de la RAM que la carte declare ──
# Le firmware n'active pas la PSRAM : toute la memoire utilisable est la RAM INTERNE de la
# puce. Au demarrage, il en reste 186 Ko sur ESP32, 150 Ko sur ESP32-S3 et 130 Ko sur ESP32-C3
# (idf.py size et sonde au demarrage, 2026-11-14). Les valeurs par defaut d'ESP-IDF laissent au
# pire 32 tampons Wi-Fi de reception (~54 Ko), 32 d'emission (~51 Ko) et 5 760 o d'envoi plus
# 5 760 o de fenetre par socket TCP : plus que tout le tas libre une fois le Wi-Fi, le web, le
# TLS et la radio en route. Mesure du 2026-11-13 sur l'ATOM (HA en mqtts, cloud, ecoute RF
# permanente, journal web suivi toutes les 2 s) : defaut = 1 937 refus de tampons Wi-Fi, web
# sourd 8 min ; borne = 0 refus, 28 a 40 Ko libres. Les enregistrements TLS sortants sont
# ramenes a 2 Ko pour tenir dans le tampon d'envoi TCP borne (sinon l'ecriture restait bloquee
# 10 s et la connexion se refaisait en boucle).
# Emission ramenee de 16 a 8 tampons, sans agregation (AMPDU) : mesure du 2026-11-15 sur l'ATOM
# (deux volets, cloud, points 6 et 7 du portail), un STOP faisait tomber le libre de 27 a 11 Ko,
# et des commandes enchainees jusqu'a 152 o : les deux liaisons MQTT tombaient. La trace des
# allocations du creux montre 13 tampons Wi-Fi d'emission de 1 696 o tenus en meme temps
# (esf_buf_alloc_dynamic), soit 22 Ko. Un tampon refuse n'est pas une perte : TCP reemet.
# Reception ramenee de 16 a 8 tampons pour la meme raison : la trace en montrait jusqu'a 17
# tenus en tout, emission et reception comptees ensemble.
# TCP rendu a 4 segments (envoi et fenetre, la valeur d'ESP-IDF) : avec 2, moins de 4 segments
# sont en vol, donc jamais 3 accuses en double, donc pas de retransmission rapide. Chaque paquet
# perdu attend l'expiration (1 s et plus, doublee a chaque perte). Sur le Wi-Fi du VLAN 20 (10 a
# 20 % de pertes au ping chez les voisins aussi), mesure du 2026-11-15 sur l'ATOM : avec 2
# segments, chaque abonnement bloquait 10 s, les deux liaisons tombaient pendant 5 tours de
# commandes simultanees sur 3 volets, et le web ne repondait plus a 2 tours sur 5. Avec 4 : deux
# passages de 5 tours, aucune coupure, web toujours present, libre au plus bas 10 Ko.
NET_BUDGET_INTERNAL_RAM = {
    "CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM": 8,
    "CONFIG_ESP_WIFI_DYNAMIC_TX_BUFFER_NUM": 8,
    "CONFIG_ESP_WIFI_AMPDU_TX_ENABLED": 0,
    "CONFIG_LWIP_TCP_SND_BUF_DEFAULT": 5760,   # 4 segments de 1 440 o
    "CONFIG_LWIP_TCP_WND_DEFAULT": 5760,
    "CONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN": 2048,
}


def sdkconfig_lines(d, src):
    """Fragment sdkconfig de la carte, ajoute a sdkconfig.defaults par CMakeLists.txt."""
    if not isinstance(d.get("psram"), bool):
        raise SystemExit("psram (true ou false) non declare dans %s : la memoire de la carte "
                         "decide de ses budgets reseau" % d["id"])
    L = ["# Engendre par tools/gen_board.py depuis %s : ne pas editer." % src,
         "# Budgets reseau bornes a la RAM interne (voir NET_BUDGET_INTERNAL_RAM)."]
    if d["psram"]:
        L.append("# PSRAM presente sur la carte mais pas activee par le firmware : la RAM "
                 "interne seule compte. L'activer (mode quad ou octal du module) est a valider "
                 "sur la carte avant d'elargir ces budgets.")
    # 0 = option desactivee : Kconfig l'ecrit « is not set », pas « =0 »
    L += ["# %s is not set" % k if v == 0 else "%s=%d" % (k, v) for k, v in NET_BUDGET_INTERNAL_RAM.items()]
    return "\n".join(L) + "\n"


def write_if_changed(path, text):
    try:
        if open(path, encoding="utf-8").read() == text:
            return  # inchange : ne pas toucher au fichier, sinon tout recompile
    except FileNotFoundError:
        pass
    open(path, "w", encoding="utf-8").write(text)


if __name__ == "__main__":
    # gen_board.py <carte.json> <board_pins.h>           (composant main, a la configuration)
    # gen_board.py --sdkconfig <carte.json> <fragment>   (CMakeLists.txt racine, avant project())
    if len(sys.argv) == 4 and sys.argv[1] == "--sdkconfig":
        write_if_changed(sys.argv[3], sdkconfig_lines(json.load(open(sys.argv[2], encoding="utf-8")), sys.argv[2]))
        sys.exit(0)
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    d = json.load(open(sys.argv[1], encoding="utf-8"))
    text = header(d)
    try:
        if open(sys.argv[2], encoding="utf-8").read() == text:
            sys.exit(0)  # inchange : ne pas toucher au fichier, sinon tout recompile
    except FileNotFoundError:
        pass
    open(sys.argv[2], "w", encoding="utf-8").write(text)
