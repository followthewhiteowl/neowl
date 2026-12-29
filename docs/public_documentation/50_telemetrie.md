# La télémétrie

Le langage intègre une **observabilité applicative** prête à l'emploi : une fois
activée, elle mesure d'elle-même le comportement du programme (temps passé dans
chaque procédure, nombre d'appels, anomalies, caractéristiques de la machine) et
exporte ces mesures au format standard **OTLP** (OpenTelemetry sur HTTP+JSON)
vers un collecteur. Aucune bibliothèque à ajouter : le collecteur est choisi par
une adresse, le reste se branche sur lui-même.

La télémétrie est **désactivée par défaut** et **anonyme** tant qu'aucune
identité n'est posée (voir § 4). Elle se met en place de deux façons
équivalentes : de manière **déclarative** dans `projet.owl`, ou **par code** avec
les fonctions de la famille **Télémétrie** (`TélémétrieConfigure`,
`TélémétrieActive`, …). Comme le reste du langage, chaque symbole
est **bilingue** FR/EN ; les formes anglaises canoniques (`TelemetryEnable`,
`Capture`, `Server`…) sont listées en fin de fiche.

## Vue d'ensemble : quatre couches

De la mesure posée dans le programme jusqu'au graphique affiché, la donnée
traverse quatre couches. Seules les deux premières relèvent du langage ; les
deux suivantes sont l'écosystème d'observabilité **standard**, assemblé et
opéré au libre choix de l'utilisateur.

```
OWL (natif)  ──OTLP──▶  Collecteur  ──▶  Backend (Prometheus)  ──▶  Dashboard (Grafana)
└ notre périmètre ┘ frontière └──────── écosystème standard, au choix ────────────┘
```

1. **OWL (natif)** — le langage mesure de lui-même (temps, appels, anomalies,
   matériel), agrège les mesures et expose la configuration de la collecte
   (§ 1 à 4).
2. **OTLP (la frontière)** — OWL émet ces mesures au format **standard**
   OTLP/HTTP+JSON. **La responsabilité d'OWL s'arrête ici** (§ 5).
3. **La collecte** — un collecteur reçoit l'OTLP et l'achemine vers un backend
   de séries temporelles, par exemple Prometheus (§ 6).
4. **L'exploitation** — un tableau de bord, par exemple Grafana, lit le backend
   et donne à voir les mesures (§ 7).

Les sections qui suivent détaillent chaque couche dans cet ordre.

## 1. Ce qui est collecté

La **portée** de collecte se compose avec l'énumération `Capture`, dont les
valeurs sont **combinables** avec `+`. Trois drapeaux, choisis à la carte :

| Valeur | Ce qu'elle capte |
|--------|------------------|
| `tempsTraitements` | Durée d'exécution des procédures, sous forme d'histogramme, avec un compteur du nombre d'appels. |
| `anomalies` | Anomalies d'exécution (erreurs du runtime), comptées comme métrique. |
| `matériel` | Caractéristiques **agrégées** de la machine hôte, jointes aux mesures comme attributs de ressource (voir ci-dessous). |

```owl
portée est un entier = tempsTraitements + anomalies + matériel
```

Seuls les drapeaux demandés sont mesurés. Une portée à `0` (aucun drapeau) ne
collecte rien, même télémétrie active. Au repos — tant que la télémétrie n'est
pas active — la collecte a un **coût nul** : aucune mesure n'est posée et aucun
fil d'envoi ne tourne.

Avec le drapeau `matériel`, le runtime joint aux mesures les attributs de
ressource suivants, lorsqu'ils sont disponibles sur la plateforme :

| Attribut de ressource | Contenu |
|-----------------------|---------|
| `host.arch` | Architecture du processeur, normalisée (`amd64`, `arm64`, `x86`, `arm32`). |
| `os.description` | Description lisible du système d'exploitation (nom et version). |
| `host.cpu.count` | Nombre de cœurs logiques du processeur. |
| `host.memory.total` | Mémoire vive totale de la machine, en octets. |

Ces attributs sont volontairement **non identifiants** : ni nom de machine, ni
adresse réseau, ni numéro de série ne sont émis. La télémétrie reste anonyme (§ 4)
y compris avec le drapeau `matériel`. Un attribut non disponible sur la plateforme
est simplement omis, sans incident.

## 2. Mise en place déclarative dans `projet.owl`

Le champ `Télémétrie` du bloc `est un Projet` décrit la configuration une fois
pour toute l'application. Posé avec `Activée = Vrai`, il **démarre la télémétrie
au lancement du projet**, avant le code de démarrage — rien d'autre à écrire.

Deux écritures équivalentes, au choix. En **littéral groupé**, entre accolades :

```owl
// projet.owl
MonApplication est un Projet
	PROPRIETES
		Langues    = [langueFrançais]
		Télémétrie = {
			Serveur       = "https://otel.interne:4318",
			Service       = "facturation",
			Environnement = "production",
			Capture       = tempsTraitements + anomalies + matériel,
			Activée       = Vrai
		}
	FIN
FIN
```

En **cascade**, un sous-champ par ligne avec l'opérateur de propriété `..` :

```owl
// projet.owl
MonApplication est un Projet
	PROPRIETES
		Langues                   = [langueFrançais]
		Télémétrie..Serveur       = "https://otel.interne:4318"
		Télémétrie..Service       = "facturation"
		Télémétrie..Environnement = "production"
		Télémétrie..Capture       = tempsTraitements + anomalies
		Télémétrie..Activée       = Vrai
	FIN
FIN
```

Les deux formes se mélangent : un littéral pose l'ensemble des champs d'un coup,
une cascade ultérieure n'ajuste qu'un sous-champ visé. Les champs omis gardent
leur valeur par défaut. Le fichier `projet.owl` et le bloc `est un Projet` sont
décrits en détail dans [Le fichier projet.owl](24_projet.md).

### Les champs de `TélémétrieParamètres`

Le champ `Télémétrie` porte une instance du type `TélémétrieParamètres`, dont les
champs valent aussi bien pour la forme déclarative que pour la configuration par
code (§ 3) :

| Champ | Rôle | Défaut |
|-------|------|--------|
| `Serveur` | Adresse de base du collecteur OTLP (ex. `"https://otel.interne:4318"`). | `""` |
| `Service` | Nom du service rapporté (attribut de ressource `service.name`). | `""` |
| `Environnement` | Environnement de déploiement (attribut `deployment.environment`). | `""` |
| `Capture` | Portée collectée, combinaison de constantes `Capture`. | `0` |
| `Activée` | État souhaité au démarrage. À `Vrai`, démarre au lancement du projet. | `Faux` |
| `Proxy` | Proxy explicite pour l'envoi. Vide = variables d'environnement. | `""` |
| `SansProxy` | Exclusions de proxy explicites. Vide = variables d'environnement. | `""` |
| `CertificatCA` | Chemin d'un fichier PEM d'autorité de certification pour valider le collecteur en TLS. Vide = autorités publiques. | `""` |

## 3. Activation par code

Quand l'activation doit dépendre d'une condition (une variable d'environnement,
un argument de lancement), la même configuration se pose à l'exécution. Le type
`TélémétrieParamètres` se remplit par propriétés, puis `TélémétrieConfigure`
l'applique et `TélémétrieActive` démarre la collecte :

```owl
cfg est un TélémétrieParamètres
cfg..Serveur       = "https://otel.interne:4318"
cfg..Service       = "facturation"
cfg..Environnement = "production"
cfg..Capture       = tempsTraitements + anomalies
TélémétrieConfigure(cfg)
TélémétrieActive()
```

Chaque `TélémétrieConfigure` **remplace entièrement** la configuration
précédente : les champs non posés repartent de leur valeur par défaut.
`TélémétrieActive` est **idempotent** — appelé alors que la télémétrie tourne
déjà, il ne fait rien.

Le reste du cycle de vie :

| Fonction | Effet |
|----------|-------|
| `TélémétrieActive` | Arme la collecte automatique et démarre l'envoi au collecteur. |
| `TélémétrieDésactive` | Coupe la collecte et arrête l'envoi (retour au coût nul). |
| `TélémétrieEstActive` | Renvoie `Vrai` si la télémétrie est active, `Faux` sinon. |
| `TélémétrieEnvoie` | Force l'envoi immédiat des mesures en attente, sans attendre le cycle automatique. |

```owl
SI TélémétrieEstActive() ALORS
	TélémétrieEnvoie() // vide la file avant un arrêt propre
	TélémétrieDésactive()
FIN
```

## 4. Confidentialité

Deux garanties par défaut :

- **Désactivée par défaut** : sans `Activée = Vrai` ni appel à
  `TélémétrieActive`, rien n'est collecté ni envoyé. L'activation est un choix
  explicite.
- **Anonyme par défaut** : aucune identité d'utilisateur n'accompagne les
  mesures. Pour associer un identifiant aux événements — afin de corréler
  l'activité d'un même compte, par exemple — il faut l'opt-in explicite
  `TélémétrieIdentifieUtilisateur` :

```owl
TélémétrieIdentifieUtilisateur("compte-batch-07")
```

L'identité ainsi posée est mémorisée et réappliquée à chaque reconfiguration.
Tant que cette fonction n'est pas appelée, les mesures restent anonymes.

## 5. La frontière OTLP

> **Frontière de responsabilité.** OWL produit et émet des mesures au format
> OTLP standard, et rien de plus. Tout ce qui vient ensuite — recevoir,
> stocker, interroger, afficher — relève de l'écosystème d'observabilité,
> assemblé et opéré librement par l'utilisateur. OWL ne prescrit ni
> collecteur, ni backend, ni tableau de bord : il parle un protocole public,
> point.

L'export suit le protocole **OTLP over HTTP** avec un corps JSON. Comme c'est un
standard, la télémétrie se branche telle quelle sur n'importe quel collecteur
compatible : un collecteur OpenTelemetry, ou une plateforme d'observabilité qui
expose un point d'entrée OTLP. Seule l'adresse du collecteur change, via le champ
`Serveur` ; le format émis reste le même.

Concrètement, avec la portée `tempsTraitements`, OWL émet un compteur
`owl.traitement.appels` (nombre d'appels par procédure) et un histogramme
`owl.traitement.duree` (durée d'exécution). La portée `anomalies` ajoute un
compteur d'anomalies. Chaque mesure est accompagnée des attributs de ressource
(service, environnement, et — avec le drapeau `matériel` — les caractéristiques
agrégées de la machine, cf. § 1).

Pour un collecteur derrière un proxy d'entreprise ou protégé par une autorité de
certification privée, trois champs couvrent les cas usuels :

```owl
cfg est un TélémétrieParamètres
cfg..Serveur      = "https://otel.interne:4318"
cfg..Service      = "facturation"
cfg..Capture      = tempsTraitements
cfg..Proxy        = "http://proxy.interne:3128"
cfg..SansProxy    = "localhost,.interne"
cfg..CertificatCA = "certs/ca-interne.pem"
TélémétrieConfigure(cfg)
TélémétrieActive()
```

Laissés vides, `Proxy` et `SansProxy` retombent sur les variables
d'environnement de proxy habituelles ; `CertificatCA` vide s'en remet aux
autorités de certification publiques. À chaque envoi, le runtime ajoute de
lui-même la version de l'application et le type de système hôte (`os.type`)
comme attributs de ressource ; les caractéristiques matérielles détaillées ne
s'ajoutent que si la portée inclut le drapeau `matériel` (§ 1).

## 6. La collecte

En aval de la frontière OTLP, un **collecteur** reçoit le flux émis par OWL et
l'achemine vers un **backend** de séries temporelles. Un montage courant : un
OpenTelemetry Collector en réception OTLP, exportant vers Prometheus.

Un package démo prêt à l'emploi est distribué séparément : il monte la chaîne
complète (collecteur, base de séries, tableau de bord) via `docker compose`,
avec son propre mode d'emploi. Plutôt que de reproduire cette configuration ici,
deux points méritent l'attention de qui câble un collecteur pour une application
OWL :

- **Temporalité delta.** OWL émet ses métriques en temporalité *delta* — chaque
  envoi porte l'écart depuis le précédent — alors que Prometheus raisonne en
  compteurs cumulatifs qui montent. Un processor `delta_to_cumulative` dans le
  collecteur fait le pont : il accumule les deltas des exécutions successives
  en séries cumulatives, ce qui rend les fonctions `rate` et `histogram_quantile`
  exploitables sur plusieurs lancements.
- **Nom des séries côté Prometheus.** L'histogramme de durée, émis sous le nom
  `owl.traitement.duree` avec une unité en microsecondes, apparaît côté
  Prometheus sous la forme `owl_traitement_duree_microseconds_bucket`, `_sum`
  et `_count` : les points deviennent des soulignés et l'unité est suffixée au
  nom. Le compteur d'appels suit la même règle de nommage
  (`owl_traitement_appels`).

## 7. L'exploitation

Dernière couche : un **tableau de bord** lit le backend et donne à voir les
mesures. Le package démo distribué séparément provisionne un tableau de bord
Grafana branché sur Prometheus, qui affiche les appels par procédure, le débit,
les durées p50 / p95, les anomalies et les attributs de ressource, avec un
aperçu du rendu.

Le parcours de bout en bout, détaillé dans le mode d'emploi du package, tient en
trois gestes : `docker compose up` pour monter la chaîne, quelques lancements du
projet démo pour l'alimenter, puis l'ouverture de Grafana pour lire le résultat.

## Aliases anglais

**Type**

| FR canon | EN canon |
|----------|----------|
| `TélémétrieParamètres` | `TelemetrySettings` |

**Champs de `TélémétrieParamètres`**

| FR canon | EN canon |
|----------|----------|
| `Serveur` | `Server` |
| `Service` | `Service` |
| `Environnement` | `Environment` |
| `Capture` | `Capture` |
| `Activée` | `Enabled` |
| `Proxy` | `Proxy` |
| `SansProxy` | `NoProxy` |
| `CertificatCA` | `CACertificate` |

**Énumération `Capture`**

| FR canon | EN canon |
|----------|----------|
| `tempsTraitements` | `treatmentTimes` |
| `anomalies` | `anomalies` |
| `matériel` | `hardware` |

**Fonctions**

| FR canon | EN canon |
|----------|----------|
| `TélémétrieConfigure` | `TelemetryConfigure` |
| `TélémétrieActive` | `TelemetryEnable` |
| `TélémétrieDésactive` | `TelemetryDisable` |
| `TélémétrieEstActive` | `TelemetryIsEnabled` |
| `TélémétrieIdentifieUtilisateur` | `TelemetryIdentifyUser` |
| `TélémétrieEnvoie` | `TelemetryFlush` |

Voir aussi : [Le fichier projet.owl](24_projet.md), [La journalisation](44_journalisation.md).
