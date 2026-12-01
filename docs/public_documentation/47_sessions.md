# Les sessions

Une application consultée en ligne sert plusieurs visiteurs à la fois. Chacun
a son propre état : les articles de son panier, le nombre de pages qu'il a
vues, l'identité sous laquelle il s'est connecté. Sans mécanisme dédié, ces
états se mélangent — l'action d'un visiteur modifie ce que voit un autre. La
**session** résout ce problème : elle associe à chaque visiteur un espace de
données qui lui est propre et qui persiste d'une requête à l'autre.

OWL gère la session de bout en bout : reconnaissance du visiteur, chargement
des données au début d'une requête, sauvegarde à la fin, transport par cookie.
Le code du service manipule une structure typée ; la plomberie reste invisible.

## Trois étages d'état

Un service en ligne manipule trois niveaux d'état, qu'il faut distinguer avec
soin car une confusion mène à des fuites de données entre visiteurs.

| Étage | Portée | Durée de vie | Partage |
|---|---|---|---|
| Globale de service | Le service entier | Vie du serveur | **Partagé** par tous les visiteurs |
| Session | Un visiteur | Entre ses requêtes | Propre à ce visiteur |
| Locale de requête | Une requête | Le temps du traitement | Jetée à la fin |

Une **globale de service** est déclarée dans le corps du service : une copie
unique, commune à tout le monde, qui vit aussi longtemps que le serveur. Elle
convient à un cache ou à un compteur global, jamais à de l'état propre à un
visiteur.

Une **variable locale** de `surRequête` naît et meurt avec la requête. Elle ne
survit pas d'un appel au suivant.

La **session** comble le manque entre les deux : un état propre à un visiteur,
conservé entre ses requêtes à lui, isolé de celui des autres.

### Un seul serveur, plusieurs visiteurs

OWL sert tous les visiteurs depuis un même serveur de longue durée, et non en
démarrant un contexte isolé par personne. Ce choix est plus léger en mémoire et
se met à l'échelle sans effort, mais il impose une règle de lecture : ce qui
est déclaré dans le corps du service est **partagé**, et seule la session est
**par visiteur**. Le partage n'est jamais implicite — il se lit dans la portée
de la déclaration.

## Une session typée

La session d'OWL n'est pas un sac de clés-chaînes où l'on range des valeurs au
hasard. C'est une **structure déclarée**, liée au service par la propriété
`SessionStructure`. Chaque champ a un nom et un type connus à la compilation.

```owl
ServiceBoutique est un ServiceREST
stSession       est une Structure
	nVues est un entier
FIN

PROPRIETES
	UrlBase          = ["api"]
	SessionStructure = stSession
FIN

Visite est une OpérationHTTP
	PROPRIETES
		Méthode  = httpGet
		Chemin   = ["visite"]
		Réponses = [httpOK]
		CodeÉtat = httpOK
	FIN
	PROCEDURE surRequête() : entier
		MoiMême..Session.nVues = MoiMême..Session.nVues + 1
		RENVOYER MoiMême..Session.nVues
	FIN
FIN
FIN
```

`MoiMême..Session` désigne la session du visiteur courant. Ses champs
s'atteignent par leur nom : `MoiMême..Session.nVues`. L'accès est **vérifié à
la compilation** — une faute de frappe sur un nom de champ est une erreur de
compilation, pas un bug silencieux qui se découvre en production :

```owl
RENVOYER MoiMême..Session.nVeus    // erreur de compilation : champ inconnu
```

C'est l'avantage décisif du typage sur les clés-chaînes. Avec un sac de
chaînes, `session["nVeus"]` renverrait une valeur vide sans prévenir. Ici, le
compilateur refuse le code avant qu'il ne tourne, et l'éditeur propose
l'autocomplétion des champs existants.

La structure peut nicher des structures, des énumérations et des tableaux :
tout ce qui se sérialise entre dans une session.

### Des défauts déterministes

Au **premier appel** d'un visiteur, aucune session n'existe encore. OWL en
crée une, remplie de **valeurs par défaut déterministes** : `0` pour un entier,
`""` pour une chaîne, `Faux` pour un booléen, vide pour un tableau. Jamais de
valeur nulle surprise. Le cookie de session est posé à cette première
rencontre, puis relu à chaque requête suivante.

Pour distinguer « jamais renseigné » de « vaut la valeur par défaut », ajouter
un champ témoin booléen ou un champ nullable à la structure.

## Trois modes de stockage

Où vivent les données de session ? Trois modes répondent à cette question, avec
des compromis différents. Le mode se choisit par `SessionParamètres..Mode` ;
**le code du service reste identique** quel que soit le mode.

| Mode | Où vivent les données | État serveur | Taille | Montée en charge |
|---|---|---|---|---|
| `sessionMémoire` (défaut) | En mémoire du serveur | Avec état | Illimitée | Store partagé requis |
| `sessionFichier` | Dans un fichier sur disque | Avec état | Illimitée | Volume partagé requis |
| `sessionCookie` | Dans le cookie, signé | Sans état | ~4 Ko max | Immédiate |

- **`sessionMémoire`** garde les données dans la mémoire du serveur, indexées
  par l'identifiant du visiteur. Rapide, taille illimitée, mais tout est perdu
  si le serveur redémarre.
- **`sessionFichier`** écrit les données dans un fichier sur disque
  (`.owl_sessions/<identifiant>.json`). Les sessions survivent à un
  redémarrage.
- **`sessionCookie`** ne garde **aucun état côté serveur** : la donnée entière
  voyage, sérialisée et signée, dans le cookie du visiteur. Le serveur peut
  redémarrer ou être remplacé sans rien perdre, ce qui facilite la montée en
  charge. En contrepartie, un cookie ne peut pas dépasser environ 4 Ko ; au
  delà, la requête échoue par une erreur claire (HTTP 500) plutôt que par une
  troncature silencieuse.

```owl
PROPRIETES
	UrlBase           = ["api"]
	SessionStructure  = stSession
	SessionParamètres = {Mode: sessionCookie, CléEnv: "OWL_SESSION_KEY"}
FIN
```

`SessionParamètres` est optionnel : sans lui, le mode `sessionMémoire`
s'applique avec des réglages sains. Déclarer `SessionParamètres` sans
`SessionStructure` est une erreur de compilation — on ne configure pas une
session qui n'existe pas.

## Sécurité

La session repose sur un principe : le serveur reconnaît un visiteur à son
cookie. Ce cookie est donc un objet sensible, et OWL applique plusieurs lignes
de défense.

**Transport.** Le cookie est posé avec le drapeau `HttpOnly` : le code côté
navigateur ne peut pas le lire, ce qui réduit la surface d'attaque. Le drapeau
`SameSite=Lax` limite son envoi depuis d'autres sites. Le drapeau `Secure`,
activable par configuration, restreint le cookie aux connexions chiffrées (à
désactiver en développement sur HTTP).

**Identifiant.** Dans les modes serveur (`sessionMémoire`, `sessionFichier`),
le cookie ne contient qu'un identifiant de 32 caractères hexadécimaux tiré
d'une source d'aléa de haute entropie. Deviner un identifiant valide par force
brute est hors de portée.

**Signature.** En mode `sessionCookie`, la donnée entière est signée par un
code d'authentification (HMAC-SHA256) calculé avec une clé secrète du serveur.
Modifier ne serait-ce qu'un octet du cookie invalide la signature : le serveur
rejette le cookie trafiqué et repart d'une session vierge. La falsification est
ainsi impossible sans connaître la clé.

**La clé secrète.** Une clé secrète ne doit **jamais** figurer dans le code
source. Deux sources sont prévues, exclusives l'une de l'autre :

- `CléEnv: "OWL_SESSION_KEY"` nomme une **variable d'environnement** que le
  framework lit au démarrage. C'est la voie recommandée en production : le
  secret reste hors du dépôt. Si la variable est absente, le serveur refuse de
  démarrer plutôt que de tourner sans protection.
- `Clé: "..."` donne la clé **en clair**. Tolérée pour une maquette ou un essai
  local, elle déclenche un **avertissement bruyant** à la compilation — une clé
  en dur dans un fichier versionné est un secret compromis.

En mode `sessionCookie`, déclarer une source de clé est **obligatoire** :
omettre `CléEnv` et `Clé` est une erreur de compilation.

**Risque résiduel.** Aucun mécanisme n'élimine le vol d'un cookie valide par un
canal non chiffré, une faille de script côté navigateur ou un poste compromis.
C'est un risque inhérent au web, atténué ici par `HttpOnly`, `Secure` et une
durée de vie courte. Servir l'application derrière HTTPS reste indispensable en
production.

## Limites de cette version

- La session est sauvegardée uniquement sur le **chemin de succès** d'une
  requête. Une requête interrompue par une erreur ne persiste pas ses
  modifications de session.
- La session est **propre à un service**. Chaque `ServiceREST` a la sienne ;
  partager une session entre plusieurs services d'un même projet est une
  évolution future.

## Pour aller plus loin

| Sujet | Référence |
|---|---|
| Les services REST | [`40_services_rest.md`](40_services_rest.md) |
| Les variables d'environnement | [`46_variables_environnement.md`](46_variables_environnement.md) |
| Le fichier `projet.owl` | [`24_projet.md`](24_projet.md) |

Pour la signature exacte d'une propriété ou d'une constante, se reporter à la
documentation de référence du symbole.
