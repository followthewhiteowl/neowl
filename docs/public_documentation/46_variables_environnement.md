# Les variables d'environnement

Une application lit souvent sa configuration en dehors de son code source :
adresse d'un serveur, nom d'une base, identifiants, clé d'API. Placer ces
valeurs dans le code est une mauvaise pratique — elles changent d'un poste à
l'autre, et un secret écrit en clair dans un fichier versionné est un secret
compromis. L'approche recommandée consiste à les lire dans l'**environnement**
du système : le même binaire se comporte différemment selon les variables
définies autour de lui, sans recompilation.

## Lire une variable

`SysVariableEnvironnement` lit la valeur d'une variable d'environnement du
système.

```owl
hote est une chaîne = SysVariableEnvironnement("DB_HOTE")
```

Trois règles simples :

- **Correspondance exacte** sur le nom. `SysVariableEnvironnement("DB")` ne
  renvoie pas la valeur de `DB_HOTE` : seule une variable nommée exactement
  `DB` est consultée.
- La **valeur seule** est retournée, jamais la paire `NOM=VALEUR`.
- Si la variable est **absente**, le résultat est une chaîne vide — à moins de
  fournir une valeur de repli en second argument.

## Valeur par défaut

Le second argument sert de repli lorsque la variable n'existe pas. Pratique
pour une configuration qui a une valeur raisonnable par défaut.

```owl
hote est une chaîne = SysVariableEnvironnement("DB_HOTE", "localhost")
port est un entier = ChaîneVersEntier(SysVariableEnvironnement("DB_PORT", "5432"))
```

Un secret, lui, n'a pas de repli sensé : son absence est une erreur de
configuration qu'il vaut mieux détecter tôt.

```owl
cle est une chaîne = SysVariableEnvironnement("API_CLE")
SI cle = "" ALORS
	Trace("API_CLE non définie — définir la variable d'environnement avant de lancer.")
SINON
	Trace("Connexion à " + hote + ":" + port)
FIN
```

## Et les fichiers de configuration ?

Lire l'environnement couvre les secrets et les quelques réglages qui varient
d'un déploiement à l'autre. Pour une configuration plus structurée, les natives
de lecture de fichiers restent disponibles : `INILit` pour un fichier `.ini`,
`JSONDésérialise` pour transformer un document JSON en structure typée. Le choix
habituel : les secrets dans l'environnement, le reste dans un fichier de
configuration lu au démarrage.

## Pour aller plus loin

| Sujet | Référence |
|---|---|
| Entrées/sorties et encodage | [`26_encodage_et_io.md`](26_encodage_et_io.md) |
| Le fichier `projet.owl` | [`24_projet.md`](24_projet.md) |

Pour la signature exacte d'une native, se reporter à la documentation de
référence du symbole.
