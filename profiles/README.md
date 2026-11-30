# Profils proposés

Un fichier par profil, `<id>.json` : une proposition ne touche qu'un fichier. Chaque profil **dérive** d'un profil
existant (`inherits`) et ne porte que ce qu'il change, exactement comme un profil écrit sur le boîtier
(Appareils › Profils) puis exporté. Le bouton « Ajouter à OpenProfalux » de l'éditeur ouvre sur GitHub la PR qui ajoute
ce fichier.

Les règles, contrôlées par la CI (`ui/scripts/gen-catalog.ts`) comme par le boîtier :

- le nom du fichier est l'identifiant du profil ;
- seuls changent le nom, la description, la marque, le type, la porteuse (`radio.freq_khz`), la modulation d'une
  copie (`radio.modulation`, `radio.deviation_khz`), les réglages d'émission (`tx`), les textes de la procédure (`instructions`) et le statut de test ; le protocole, la méthode, la bande et les
  modèles ne se changent pas ;
- la porteuse est dans une bande qu'une carte du dépôt autorise ;
- jamais d'identité d'appareil : ni adresse, ni numéro de série, ni compteur, ni code capturé, ni nom de pièce.

À la construction du firmware, `tools/assemble_profiles.py` les ajoute au catalogue du projet
(`firmware/main/web/profiles.json`). Le modèle complet est dans `docs/PROFILES.md`.
