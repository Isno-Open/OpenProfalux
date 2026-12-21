#!/usr/bin/env python3
"""Engendre board_pins.h depuis une declaration de carte, et son fragment sdkconfig.

    python3 tools/gen_board.py boards/isno-super.json build/board/board_pins.h [boards/mikrobus/oled-c.json]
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

Le troisieme argument, facultatif, est l'ecran qu'on peut brancher sur le mikroBUS (voir
mikrobus_lines) : une Click, declaree a part parce qu'elle se branche sur n'importe quelle carte
qui a un mikroBUS.

Les noms de macros sont ceux QUE LE CODE d'OpenProfalux lit deja
(CC1101_PIN_*, LED_*, BTN_PIN_DEBUG_*), pas ceux d'OpenRFTest : chaque firmware
garde son vocabulaire, seul le format de la declaration est partage.
"""
import json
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


# ── LED d'etat RGB (ui.led_rgb), meme declaration que isno-launcher ──
# `led_rgb_kind` dit comment elle se pilote. Seule la sorte « discrete » (trois broches, une par
# couleur) est connue : une autre (WS2812 adressable) demanderait un autre pilote, refusee ici
# plutot que pilotee de travers. Les noms sont des valeurs de la declaration, pas des identifiants.
LED_RGB_KIND_DISCRETE = "discrete"
# Le nom C de chaque sorte, tel que status_led.h l'enumere.
LED_RGB_KIND_C = {LED_RGB_KIND_DISCRETE: "STATUS_LED_KIND_RGB_DISCRETE"}
LED_RGB_KIND_NONE_C = "STATUS_LED_KIND_NONE"
# Les canaux, dans l'ordre des macros engendrees. Chaque canal a SA broche et SA luminosite.
# Les canaux d'une LED RGB, cles de `led_rgb` dans la declaration de la carte.
LED_CHANNEL_RED, LED_CHANNEL_GREEN, LED_CHANNEL_BLUE = "red", "green", "blue"
LED_RGB_CHANNELS = (LED_CHANNEL_RED, LED_CHANNEL_GREEN, LED_CHANNEL_BLUE)
LED_BRIGHTNESS_MAX_PCT = 100


def led_rgb_lines(d):
    """La LED RGB d'etat, si la carte en declare une (ui.led_rgb). Sans elle, la sorte vaut
    STATUS_LED_KIND_NONE et les broches -1 : le firmware ne pilote aucune LED d'etat, comme
    avant. Une declaration incomplete est REFUSEE : une broche oubliee laisserait une couleur
    eteinte sans le dire, une luminosite absente n'a pas de valeur par defaut honnete."""
    ui = d.get("ui", {})
    rgb = ui.get("led_rgb")
    if rgb is None:
        for k in ("led_rgb_kind", "led_brightness_pct"):
            if k in ui:
                raise SystemExit("ui.%s declare sans ui.led_rgb dans %s" % (k, d["id"]))
        L = ["", "/* Pas de LED RGB d'etat declaree (ui.led_rgb) : aucune n'est pilotee. */",
             "#define LED_RGB_KIND         %s" % LED_RGB_KIND_NONE_C]
        L += ["#define LED_PIN_%-13s -1" % c.upper() for c in LED_RGB_CHANNELS]
        L += ["#define LED_BRIGHTNESS_%-6s 0" % ("%s_PCT" % c.upper()) for c in LED_RGB_CHANNELS]
        return L
    kind = ui.get("led_rgb_kind")
    if kind not in LED_RGB_KIND_C:
        raise SystemExit("ui.led_rgb_kind %r inconnu dans %s (attendu %s)"
                         % (kind, d["id"], "|".join(LED_RGB_KIND_C)))
    pct = ui.get("led_brightness_pct")
    if not isinstance(pct, dict):
        raise SystemExit("ui.led_brightness_pct absent dans %s : la luminosite de chaque canal se declare" % d["id"])
    if set(rgb) != set(LED_RGB_CHANNELS) or set(pct) != set(LED_RGB_CHANNELS):
        raise SystemExit("ui.led_rgb et ui.led_brightness_pct de %s doivent porter exactement %s"
                         % (d["id"], ", ".join(LED_RGB_CHANNELS)))
    pins = {}
    for c in LED_RGB_CHANNELS:
        p, b = rgb[c], pct[c]
        if not isinstance(p, int) or isinstance(p, bool) or p < 0:
            raise SystemExit("ui.led_rgb.%s invalide dans %s : %r" % (c, d["id"], p))
        if not isinstance(b, int) or isinstance(b, bool) or not 0 <= b <= LED_BRIGHTNESS_MAX_PCT:
            raise SystemExit("ui.led_brightness_pct.%s hors de 0..%d dans %s : %r"
                             % (c, LED_BRIGHTNESS_MAX_PCT, d["id"], b))
        pins[c] = p
    if len(set(pins.values())) != len(LED_RGB_CHANNELS):
        raise SystemExit("ui.led_rgb de %s : deux canaux sur la meme broche" % d["id"])
    if ui.get("led", -1) not in pins.values():
        raise SystemExit("ui.led de %s doit etre l'un des canaux de ui.led_rgb" % d["id"])
    if not isinstance(ui.get("led_active_high"), bool):
        raise SystemExit("ui.led_active_high non declare dans %s : la polarite d'une LED RGB se declare" % d["id"])
    L = ["",
         "/* LED RGB d'etat (ui.led_rgb, sorte %s), pilotee par status_led_target.c seul. */" % kind,
         "#define LED_RGB_KIND         %s" % LED_RGB_KIND_C[kind]]
    L += ["#define LED_PIN_%-13s %d" % (c.upper(), pins[c]) for c in LED_RGB_CHANNELS]
    L += ["#define LED_BRIGHTNESS_%-6s %d" % ("%s_PCT" % c.upper(), pct[c]) for c in LED_RGB_CHANNELS]
    return L


# Broches d'un connecteur mikroBUS, dans l'ordre de sa specification (MikroE, mikroBUS standard v2.00).
MIKROBUS_PINS = ("an", "rst", "cs", "sck", "miso", "mosi", "pwm", "int")
# Bus SPI de l'ecran du mikroBUS : un AUTRE bus que celui des radios (CC1101_SPI_HOST = SPI2_HOST),
# pour que l'ecran ne touche jamais au bus ou passent les trames. Seules ces puces ont un second
# bus SPI d'usage general ; une carte a mikroBUS sur une autre puce est refusee plutot que de
# partager le bus des radios en silence.
MIKROBUS_SPI_HOST_BY_MCU = {"esp32": "SPI3_HOST", "esp32s3": "SPI3_HOST"}
# Controleurs d'ecran que le firmware sait piloter (display.c).
DISPLAY_CONTROLLERS = ("ssd1351",)
# Roles de l'ecran, tous obligatoires : la Click les relie a une broche du mikroBUS.
DISPLAY_ROLES = ("cs", "dc", "rst", "enable", "rw")
# Reglages du SSD1351 que la declaration de l'ecran doit porter (voir boards/mikrobus/oled-c.json).
SSD1351_PANEL_U8 = ("remap", "start_line", "display_offset", "vcomh", "clock_div", "precharge",
                    "precharge2", "master_contrast", "master_contrast_dim")
SSD1351_PANEL_TRIPLES = ("contrast", "vsl")


def board_gpios(d):
    """Tous les GPIO que la carte declare, sauf ceux du mikroBUS : radios, bus, interface, reserve."""
    used = {}
    for r in d.get("radios", []):
        for k, v in r["pins"].items():
            if k not in ("sck", "miso", "mosi"):   # bus SPI partage des radios : compte une fois ci-dessous
                used[int(v)] = "radio %s %s" % (r.get("band"), k)
        for k in ("sck", "miso", "mosi"):
            used[int(r["pins"][k])] = "SPI des radios %s" % k
    for block in ("i2c", "uart", "usb", "secure_element"):
        for k, v in d.get(block, {}).items():
            if isinstance(v, int) and k != "address":
                used[v] = "%s %s" % (block, k)
    ui = d.get("ui", {})
    for k in ("button", "led"):
        if isinstance(ui.get(k), int) and ui[k] >= 0:
            used[ui[k]] = "ui %s" % k
    for k, v in ui.get("led_rgb", {}).items():
        used[int(v)] = "ui led_rgb %s" % k
    return used


def mikrobus_lines(d, disp, disp_src):
    """Le mikroBUS de la carte et l'ecran qu'on peut y brancher. Absent de la carte : BOARD_HAS_MIKROBUS 0,
    et le firmware ne compile pas le pilote d'ecran (display.c sous cette garde)."""
    mb = d.get("mikrobus")
    if not mb:
        return ["", "#define BOARD_HAS_MIKROBUS   0"]
    missing = [p for p in MIKROBUS_PINS if not isinstance(mb.get(p), int)]
    if missing:
        raise SystemExit("mikrobus de %s incomplet : %s" % (d["id"], ", ".join(missing)))
    pins = [mb[p] for p in MIKROBUS_PINS]
    if len(set(pins)) != len(pins):
        raise SystemExit("mikrobus de %s : deux broches sur le meme GPIO" % d["id"])
    used = board_gpios(d)
    for p in MIKROBUS_PINS:
        if mb[p] in used:
            raise SystemExit("mikrobus %s de %s sur GPIO%d, deja pris par %s" % (p, d["id"], mb[p], used[mb[p]]))
    host = MIKROBUS_SPI_HOST_BY_MCU.get(d.get("mcu"))
    if not host:
        raise SystemExit("mikrobus de %s : la puce %s n'a pas de second bus SPI connu pour l'ecran (%s)"
                         % (d["id"], d.get("mcu"), ", ".join(sorted(MIKROBUS_SPI_HOST_BY_MCU))))
    L = [
        "",
        "/* Connecteur mikroBUS (voir boards/%s.json), sur un bus SPI distinct de celui des radios. */" % d["id"],
        "#define BOARD_HAS_MIKROBUS   1",
        "#define MIKROBUS_SPI_HOST    %s" % host,
    ]
    L += ["#define MIKROBUS_PIN_%-7s %d" % (p.upper(), mb[p]) for p in MIKROBUS_PINS]
    if disp is None:
        raise SystemExit("la carte %s a un mikroBUS : l'ecran a y brancher doit etre donne (3e argument)" % d["id"])
    ctrl = disp.get("controller")
    if ctrl not in DISPLAY_CONTROLLERS:
        raise SystemExit("ecran %s : controleur %r non pris en charge (%s)" % (disp_src, ctrl, ", ".join(DISPLAY_CONTROLLERS)))
    roles = disp.get("pins", {})
    unknown = set(roles) - set(DISPLAY_ROLES)
    if unknown:
        raise SystemExit("ecran %s : role inconnu %s" % (disp_src, ", ".join(sorted(unknown))))
    for role in DISPLAY_ROLES:
        if roles.get(role) not in MIKROBUS_PINS:
            raise SystemExit("ecran %s : le role %s doit nommer une broche du mikroBUS (%s), pas %r"
                             % (disp_src, role, ", ".join(MIKROBUS_PINS), roles.get(role)))
    taken = [roles[r] for r in DISPLAY_ROLES] + ["sck", "mosi"]
    if len(set(taken)) != len(taken):
        raise SystemExit("ecran %s : deux roles sur la meme broche du mikroBUS" % disp_src)
    for k in ("width", "height", "col_offset", "row_offset", "spi_hz", "enable_level", "rw_level"):
        if not isinstance(disp.get(k), int) or disp[k] < 0:
            raise SystemExit("ecran %s : %s absent ou negatif" % (disp_src, k))
    for k in ("enable_level", "rw_level"):
        if disp[k] not in (0, 1):
            raise SystemExit("ecran %s : %s vaut 0 ou 1" % (disp_src, k))
    panel = disp.get("panel", {})
    for k in SSD1351_PANEL_U8:
        if not isinstance(panel.get(k), int) or not 0 <= panel[k] <= 255:
            raise SystemExit("ecran %s : panel.%s absent ou hors d'un octet" % (disp_src, k))
    for k in SSD1351_PANEL_TRIPLES:
        v = panel.get(k)
        if not (isinstance(v, list) and len(v) == 3 and all(isinstance(x, int) and 0 <= x <= 255 for x in v)):
            raise SystemExit("ecran %s : panel.%s doit etre trois octets" % (disp_src, k))
    L += [
        "",
        "/* Ecran branche sur le mikroBUS : %s (voir %s). */" % (disp.get("name", disp.get("id")), disp_src),
        "/* Chaque role est une broche du mikroBUS ci-dessus, nommee par la declaration de l'ecran. */",
    ]
    L += ["#define DISPLAY_PIN_%-7s MIKROBUS_PIN_%s   /* %s */" % (r.upper(), roles[r].upper(), roles[r]) for r in DISPLAY_ROLES]
    L += [
        "#define DISPLAY_PIN_SCK     MIKROBUS_PIN_SCK",
        "#define DISPLAY_PIN_MOSI    MIKROBUS_PIN_MOSI",
        "#define DISPLAY_ENABLE_LEVEL %d" % disp["enable_level"],
        "#define DISPLAY_RW_LEVEL     %d" % disp["rw_level"],
        "#define DISPLAY_SPI_HZ       %d" % disp["spi_hz"],
        "#define DISPLAY_WIDTH        %d" % disp["width"],
        "#define DISPLAY_HEIGHT       %d" % disp["height"],
        "#define DISPLAY_COL_OFFSET   %d" % disp["col_offset"],
        "#define DISPLAY_ROW_OFFSET   %d" % disp["row_offset"],
    ]
    L += ["#define SSD1351_%-20s 0x%02X" % (k.upper(), panel[k]) for k in SSD1351_PANEL_U8]
    L += ["#define SSD1351_%-20s { 0x%02X, 0x%02X, 0x%02X }" % ((k.upper(),) + tuple(panel[k])) for k in SSD1351_PANEL_TRIPLES]
    return L


# Frequence du bus SPI du CC1101. Mesure du 2026-11-29 (docs/MESURES-RF.md) : a 6 MHz demandes
# (5,71 MHz reels sur l'ESP32), une ecriture EN RAFALE (file d'emission, PATABLE) sort avec environ
# deux octets sur trois decales d'un bit, sur un montage a fils comme sur le circuit de la Super ;
# juste de 1 a 5 MHz. Les registres, relus apres ecriture, ne le montrent pas, et la file ne se
# relit pas : rien ne signale le defaut. Le bus ne transporte que des reglages et de courtes
# trames, la vitesse n'apporte rien : 1 MHz quand la carte ne declare rien. Une carte qui declare
# plus (spi_freq_hz dans son fichier) le fait sur sa propre mesure, a noter dans son _comment.
SPI_FREQ_DEFAULT_HZ = 1_000_000

def header(d, disp=None, disp_src=""):
    ui = d.get("ui", {})
    radio = pick_radio(d)
    pins = radio["pins"]
    bands = {str(b["radio"]): b for b in d.get("bands_allowed_khz", [])}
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
    L += led_rgb_lines(d)
    L += ethernet_lines(d)
    L += init_gpio_lines(d)
    L += mikrobus_lines(d, disp, disp_src)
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
    # gen_board.py <carte.json> <board_pins.h> [ecran.json]  (composant main, a la configuration)
    # gen_board.py --sdkconfig <carte.json> <fragment>   (CMakeLists.txt racine, avant project())
    if len(sys.argv) == 4 and sys.argv[1] == "--sdkconfig":
        write_if_changed(sys.argv[3], sdkconfig_lines(json.load(open(sys.argv[2], encoding="utf-8")), sys.argv[2]))
        sys.exit(0)
    if len(sys.argv) not in (3, 4):
        raise SystemExit(__doc__)
    d = json.load(open(sys.argv[1], encoding="utf-8"))
    disp = json.load(open(sys.argv[3], encoding="utf-8")) if len(sys.argv) == 4 else None
    text = header(d, disp, sys.argv[3] if len(sys.argv) == 4 else "")
    try:
        if open(sys.argv[2], encoding="utf-8").read() == text:
            sys.exit(0)  # inchange : ne pas toucher au fichier, sinon tout recompile
    except FileNotFoundError:
        pass
    open(sys.argv[2], "w", encoding="utf-8").write(text)
