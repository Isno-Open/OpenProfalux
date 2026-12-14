# Banc de test cloud_enroll

Décisions du cloud sorties des handlers HTTP pour être testables (`firmware/main/cloud_enroll.c`) :

- `cloud_bundle_ok` : le bundle reçu à l'appairage (`/api/cloud/pair`) est-il exploitable (device_id,
  broker_url, CA, cert, clé tous présents et non vides) ? Refuser évite un provisioning à moitié fait.
- `cloud_store_certs` : l'enregistrement des trois certificats d'un appairage, en tout ou rien. Les
  anciens sont gardés en RAM puis effacés pour faire la place, les neufs écrits ; si un seul échoue, les
  neufs partiels sont effacés et les anciens remis. Mesuré le 2026-12-01 sur l'ATOM : 31 entrées NVS
  libres pour environ 130 à écrire, l'écriture échouait sans bruit et le boîtier prenait le nouvel
  identifiant avec l'ancien certificat. Le banc simule une NVS bornée qui écrit le neuf avant de
  libérer l'ancien (T10 à T15).
- `cloud_want` : le cloud doit-il tourner (Wi-Fi up + URL broker + interrupteur `cloud_on`) ? Utilisé
  au boot ET par `/api/cloud/toggle`.

Unité PURE, testée sur PC :

    cc -std=gnu11 -Wall -Wextra -Wno-unused-parameter -fsanitize=address -g \
       -I main -I ../../main main/test_main.c ../../main/cloud_enroll.c -o cloud_enroll_host_test
    ./cloud_enroll_host_test

`check_wiring.py` vérifie que le firmware se sert de tout ça : `cloud_apply_bundle` appelle
`cloud_store_certs`, aucun certificat cloud ne s'écrit ailleurs (sauf l'effacement de l'oubli), et
`mqtt_cloud_start` refuse de démarrer sans certificat client. La CI le lance, puis le relance sur une
copie où l'appel est retiré, et exige qu'il échoue.
