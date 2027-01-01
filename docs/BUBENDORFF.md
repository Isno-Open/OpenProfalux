# Volets Bubendorff 868,95 MHz

**État : en test.** Le calcul des trames est vérifié, rien n'a encore été essayé sur un volet. Ne pas annoncer
Bubendorff comme pris en charge avant un premier retour.

Concerne les volets radio Bubendorff en 868,95 MHz. Les modèles en 433,92 MHz et les modèles Zigbee parlent
d'autres protocoles, non traités ici.

## La radio

| | |
|---|---|
| Porteuse | 868,950 MHz |
| Modulation | OOK, 2500 bauds, une unité dure 400 µs |
| Bit | 1 = haut puis bas, 0 = bas puis haut, bit faible d'abord |
| Un envoi | 20 unités de silence, 4 blocs de trame, 4 blocs de quinze octets `FF` : 0,9 s |
| Un bloc | 25 unités de porteuse, bit de départ (bas puis haut), 15 octets, 12 unités de silence |
| Un appui | deux envois, environ 1,8 s |

Le boîtier compte le mouvement à partir de la fin de l'appui. Si le moteur part dès le premier envoi, un arrêt à
mi-course tombe jusqu'à 1,8 s trop tard : à mesurer.

Le rôle des blocs `FF` est inconnu. Le boîtier n'écoute pas encore les télécommandes Bubendorff.

## La trame

| Octets | Contenu |
|---|---|
| 0 | `A6` |
| 1 à 3 | source : `01`, puis 16 bits propres à l'émetteur |
| 4 et 5 | `00 01` |
| 6 et 7 | mot de compteur, d'une suite de 16 bits : ce n'est pas le compteur en clair |
| 8 à 11 | code tournant, calculé avec la source, la graine et le compteur |
| 12 | commande : `00` montée, `01` descente, `0A` stop ; `80` en plus sur les neuf premiers compteurs |
| 13 et 14 | CRC-16/ARC des octets 0 à 12, octet fort d'abord |

Au compteur 0, le code tournant est remplacé par la **graine en clair**. Le calcul complet est dans
`firmware/main/bubendorff.c`.

## L'identité du boîtier

Chaque volet créé reçoit une source et une graine tirées au hasard par le boîtier. La graine est un secret : elle
n'apparaît ni dans l'interface ni dans le journal. Elle est dans la sauvegarde, à garder pour soi.

## L'enrôlement

Gestes des notices Bubendorff, avec la télécommande principale (celle qui porte un numéro de série) :

1. Couper le courant 7 secondes au disjoncteur, le remettre : 40 minutes pour programmer. Pas de coupure en solaire.
2. Les trois touches ensemble plus de 4 secondes, puis montée plus d'une seconde. Le volet répond à chaque fois.
   Certains modèles demandent un autre geste.
3. Nouvel émetteur : deux appuis courts sur montée. **Va-et-vient court = ajouté, va-et-vient long = supprimé.**
4. Télécommande principale : un appui court sur descente pour valider.

Un volet accepte quatre émetteurs supplémentaires. Présenter un émetteur déjà connu le supprime : le boîtier ne répète
donc jamais seul.

Côté boîtier, **Premier appui** émet une montée au compteur 0, qui contient la graine et un premier code. **Second
appui** émet une montée ordinaire, au compteur 2. Page rechargée en cours de route : recréer un volet du même nom
reprend celui qui existe.

## À vérifier sur un vrai volet

- Un envoi du boîtier compte-t-il pour un appui ou pour deux ?
- Le volet accepte-t-il une graine tirée au hasard ?
- Obéit-il ensuite à montée, stop et descente ?
- La durée d'antenne par commande tient-elle dans le temps d'émission permis à 868,95 MHz ?

Le plus utile à envoyer : la marque et le modèle du moteur, une photo de la télécommande, et ce que le volet a fait à
chaque appui.
