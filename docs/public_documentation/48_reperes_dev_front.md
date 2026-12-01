# Faire du web avec OWL

*Une approche éprouvée de rendu côté serveur — pas la seule.*

Ce chapitre situe OWL dans le paysage du développement web, puis décrit une
façon concrète de construire une application : rendre le HTML sur le serveur,
l'envoyer complet au navigateur, et n'échanger ensuite que ce qui change. Cette
approche est **une proposition parmi d'autres**, présentée ici de bout en bout
pour qu'elle soit reproductible — y compris sans assistance d'outil. Chaque
sujet pointé renvoie au chapitre qui le détaille, plutôt que d'être réexpliqué.

## 1. Les familles du web

Produire une page web consultable, c'est répondre à une question : **qui
construit le HTML que voit le navigateur, et à quel moment ?** Trois grandes
familles répondent différemment.

**Rendu côté serveur (SSR).** Le serveur assemble la page complète et l'envoie
prête à afficher. Le navigateur reçoit du HTML qu'il n'a plus qu'à peindre. À
chaque interaction notable, il redemande au serveur une page — ou un fragment
de page — déjà rendue. C'est le modèle historique du web, modernisé par des
familles comme Hotwire (Rails), LiveView (Phoenix) ou `templ` (Go).

**Rendu côté client.** Le serveur envoie une page quasi vide et un paquet de
JavaScript. C'est ce code, exécuté dans le navigateur, qui construit l'interface,
la met à jour et dialogue avec le serveur en arrière-plan pour récupérer des
données brutes. Sa forme la plus répandue est l'**application monopage** (SPA,
*single-page application*), bâtie avec React, Vue ou Angular.

**Hybride.** Diverses approches mélangent les deux : une première page rendue
par le serveur pour l'affichage immédiat, puis une prise en main par du
JavaScript côté client qui « réhydrate » l'interface. Les cadres applicatifs
complets (type Next.js, Nuxt, SvelteKit) explorent ce terrain.

Quatre axes séparent ces familles :

| Axe | Rendu côté serveur | Rendu côté client |
|---|---|---|
| **Étape de build / transpilation** | Souvent absente : le serveur produit directement le HTML. | Requise : le code source est transpilé et empaqueté avant d'être servi. |
| **DOM virtuel** | Aucun : le navigateur peint le HTML reçu. | Central : une copie mémoire de l'arbre sert à calculer les mises à jour. |
| **État client à réconcilier** | Minimal : l'état de référence vit sur le serveur. | Important : l'état vit dans le navigateur et doit rester cohérent avec le serveur. |
| **Temps réel / collaboratif** | Par flux poussés depuis le serveur, ajoutés au besoin. | Naturel une fois l'état client en place, au prix de sa gestion. |

Aucune famille n'est « meilleure » dans l'absolu : le choix se fait selon les
**besoins et les priorités** de l'application. Un besoin de fonctionnement
**hors-ligne** ou de **collaboration temps réel riche** pousse vers le rendu
client, qui garde l'état dans le navigateur. Un site centré sur du **contenu, des
formulaires, des écrans de gestion** pousse vers le rendu serveur : premier
affichage rapide, code linéaire, peu de machinerie côté navigateur — au prix d'un
aller-retour réseau à chaque changement majeur. Le rendu client, lui, paie son
interactivité par une chaîne de build, un état à synchroniser et plus de code à
maintenir ; l'hybride vise les deux au prix de la complexité. On choisit donc
d'abord selon ce que l'application exige en premier.

## 2. Où se situe OWL

OWL ne s'enferme dans aucune famille : il **propose et prend en charge**, pour
l'instant, l'approche du **rendu côté serveur**. Le serveur construit la page à
partir d'un code typé et lisible, l'envoie complète, puis échange de petits
fragments au fil des interactions. C'est **une façon de faire éprouvée**, offerte
clé en main — pas une vérité unique, et rien n'interdit d'adosser OWL à un front
en rendu client servi en fichiers statiques. D'autres approches pourront être
prises en charge plus tard ; celle-ci est la première.

## 3. Le partage des responsabilités

Rendre côté serveur ne veut pas dire tout faire sur le serveur. Trois rôles se
répartissent le travail, du plus central au plus local.

- **Le serveur rend le HTML.** C'est le rôle principal : une `OpérationHTTP`
  répond à une requête en construisant un arbre `HtmlNœud`, échappé par défaut.
  Voir [L'atelier HTML](45_atelier_html.md) (`owl learn html`).
- **Une bibliothèque JavaScript gère l'échange de fragments.** Un petit script
  côté navigateur (servi comme un simple fichier `.js`) intercepte un clic ou un
  envoi de formulaire, demande au serveur un **fragment de HTML**, puis remplace
  la portion de page concernée — sans recharger toute la page. Le représentant
  courant est [htmx](https://htmx.org).
- **Une autre bibliothèque JavaScript gère l'interactivité purement locale.**
  Ouvrir un menu, basculer une classe, afficher un panneau : ces gestes n'ont pas
  besoin du serveur. Un petit script déclaratif (lui aussi un simple fichier
  `.js`) les traite directement dans la page. Le représentant courant est
  [Alpine](https://alpinejs.dev).

**htmx et Alpine sont interchangeables.** Ils sont cités comme représentants
d'un genre, pas imposés : ce sont des bibliothèques clientes ordinaires, servies
en statique, que d'autres équivalents peuvent remplacer sans rien changer à la
façon dont OWL rend le HTML. OWL ne dépend d'aucune des deux.

### Guide de décision

Pour une interaction donnée, trois questions dans l'ordre :

| La question | La réponse |
|---|---|
| L'interaction a-t-elle besoin de données ou de logique qui vivent sur le serveur (base, session, calcul) ? | **Le serveur.** Une `OpérationHTTP` rend la page ou le fragment à jour. |
| Faut-il rafraîchir une portion de page sans tout recharger, à partir d'un contenu que le serveur sait produire ? | **Un fragment.** Une bibliothèque type htmx demande au serveur et remplace la zone visée. |
| L'interaction est-elle purement visuelle et locale, sans rien demander au serveur ? | **Du JavaScript local.** Une bibliothèque type Alpine la traite dans la page. |

La règle tient en une phrase : **tant qu'une donnée de référence est en jeu, le
serveur tranche** ; le client ne gère que le confort visuel immédiat.

## 4. La boucle de dev

Le geste quotidien est une seule commande :

```
owl dev accueil.owl
```

Aucun paramètre n'est obligatoire : par défaut le service écoute sur
**`127.0.0.1:8080`** (surchargeable avec `--port N` et `--bind adresse`). La
commande sert le service **et** surveille les fichiers : à chaque sauvegarde d'un
`.owl` (ou d'un asset du dossier `static/`, introduit au § 5), le code est
recompilé si besoin et le navigateur se rafraîchit seul. On édite, on regarde, on
recommence — sans redémarrage manuel. Si une compilation échoue, le serveur en
cours continue de tourner avec la dernière version valide, le temps de corriger.

Pour un usage non interactif — une démonstration, un déploiement — `owl serve`
sert la même application **sans** le rechargement automatique :

```
owl serve accueil.owl
```

Détail des options d'écoute (`--port`, `--bind`) :
[Les services REST](40_services_rest.md) (`owl learn rest`), section « Lancer le
serveur ».

## 5. Un fil rouge minimal

L'objectif de cette section : un projet complet, reproductible tel quel. Un
service qui compte les visites d'un visiteur et affiche une page qui l'indique,
avec les bibliothèques clientes servies à côté.

### Arborescence du projet

```
mon_site/
├── projet.owl          # marque la frontière du projet (bloc « est un Projet » minimal)
├── accueil.owl         # le ServiceREST et ses opérations
└── static/             # fichiers servis tels quels (montés par FichiersStatiques)
    ├── htmx.min.js     # https://htmx.org   (bibliothèque de fragments)
    ├── alpine.min.js   # https://alpinejs.dev (interactivité locale)
    └── style.css       # la feuille de style du site
```

Le fichier `projet.owl` marque la **frontière du projet** et active le scan des
sous-dossiers. Il déclare un bloc `est un Projet` minimal — au moins la langue :

```owl
MonSite est un Projet
	PROPRIETES
		Langues = ["fr"]
	FIN
FIN
```

Les bibliothèques clientes et la feuille de style sont de simples fichiers
déposés dans `static/` : aucune installation, aucun empaquetage. Les télécharger
une fois depuis les adresses indiquées en commentaire suffit.

### Le service

```owl
Accueil est un ServiceREST

	stSession est une Structure
		nVisites est un entier
	FIN

	PROPRIETES
		UrlBase           = ["app"]
		SessionStructure  = stSession
		// Monte le dossier static/ sous /app/static/ :
		//   htmx.min.js  -> https://htmx.org
		//   alpine.min.js -> https://alpinejs.dev
		FichiersStatiques = {PréfixeUrl: ["static"], DossierSource: "static"}
	FIN

	Page est une OpérationHTTP
		PROPRIETES
			Méthode  = httpGet
			Chemin   = ["accueil"]
			Réponses = [httpOK]
			CodeÉtat = httpOK
		FIN
		PROCEDURE surRequête()
			MoiMême..Session.nVisites = MoiMême..Session.nVisites + 1

			// Le <head> charge la feuille de style et les deux bibliothèques clientes.
			style  est un HtmlNœud = {Balise = link,   Attributs = {"rel": "stylesheet", "href": "/app/static/style.css"}}
			htmx   est un HtmlNœud = {Balise = script, Attributs = {"src": "/app/static/htmx.min.js"}}
			alpine est un HtmlNœud = {Balise = script, Attributs = {"src": "/app/static/alpine.min.js", "defer": Vrai}}
			tête   est un HtmlNœud = {Balise = head, Enfants = [style, htmx, alpine]}

			// Le <body> affiche le compteur de visites de la session.
			titre    est un HtmlNœud = {Balise = h1, Enfants = ["Bienvenue"]}
			compteur est un HtmlNœud = {Balise = p,  Enfants = ["Visite numéro " + MoiMême..Session.nVisites]}
			corps    est un HtmlNœud = {Balise = body, Enfants = [titre, compteur]}

			// On assemble la page, puis on la pose comme corps de la réponse.
			page est un HtmlNœud = {Balise = html, Enfants = [tête, corps]}
			MoiMême..Réponse..Corps = page
		FIN
	FIN
FIN
```

### Le mapping des fichiers statiques

`FichiersStatiques` relie un **préfixe d'URL** à un **dossier disque** : ici
`PréfixeUrl: ["static"]` placé sous `UrlBase = ["app"]` expose le dossier
`static/` à l'URL `/app/static/`. Une requête sur `/app/static/style.css`
renvoie le contenu du fichier `static/style.css` ; `/app/static/htmx.min.js`
renvoie `static/htmx.min.js`. C'est pourquoi les balises `<link>` et `<script>`
de la page pointent vers `/app/static/...` : le chemin d'URL miroite le chemin
disque sous le préfixe monté.

L'affectation d'un `HtmlNœud` à `MoiMême..Réponse..Corps` le restitue en
`text/html`. `MoiMême..Session` désigne la session du visiteur courant ; son
champ `nVisites` est vérifié à la compilation. Lancer le tout avec rechargement
automatique :

```
owl dev accueil.owl
```

Le détail du montage (déduction du `Content-Type`, sous-dossiers, sécurité) est
dans [Les services REST](40_services_rest.md) (`owl learn rest`), section
« Servir des fichiers statiques ».

## 6. Déployer

**Le modèle à avoir en tête.** Une application web OWL n'est pas un ensemble de
fichiers déposés dans la racine d'un serveur web (le modèle d'un site statique ou
de PHP). C'est un **serveur HTTP autonome** : l'exécutable est un **processus qui
tourne en continu et écoute un port**, rend lui-même le HTML et sert ses assets.
On ne l'« héberge » pas *dans* IIS ou Apache — on les place **devant**, en
reverse-proxy. C'est le déploiement d'un serveur applicatif auto-hébergé, comme
une application Node, Go ou ASP.NET Core.

Passer de la boucle de dev à une mise en ligne se fait alors par briques,
détaillées dans leurs chapitres respectifs :

- **Packager le binaire serveur.** `owl-build` reconnaît un projet qui déclare
  un `ServiceREST` et en produit un **exécutable serveur autonome** : un seul
  fichier à déployer, sans interpréteur ni dépendance hôte. Voir
  [Packager une application](43_packaging.md) (`owl learn packaging`),
  section « Packager un serveur (ServiceREST) ».
- **Ouvrir au réseau.** Par défaut le serveur n'écoute que sur `127.0.0.1`.
  Exposer à l'extérieur se fait au lancement, avec `--bind 0.0.0.0` et
  `--port N`. Voir [Les services REST](40_services_rest.md)
  (`owl learn rest`), section « Lancer le serveur ».
- **Placer derrière un reverse-proxy avec terminaison TLS.** Le serveur OWL
  écoute en local (ex. `127.0.0.1:8080`) ; un intermédiaire reçoit le trafic
  public, assure le HTTPS et transmet la requête au port de l'exécutable —
  **IIS** (module *Application Request Routing*), **Apache** (`mod_proxy` :
  `ProxyPass`), **nginx** (`proxy_pass`), HAProxy… Les en-têtes
  `X-Forwarded-For` / `X-Forwarded-Proto` posés par la passerelle se lisent dans
  `MoiMême..Requête..Entêtes`. Voir
  [Les services REST](40_services_rest.md) (`owl learn rest`), section
  « Répondre » (lecture des en-têtes de la requête entrante).
- **Fournir les secrets par l'environnement.** Clé de signature de session, clé
  d'API, identifiants : jamais dans le code source, toujours lus dans
  l'environnement du processus. Voir
  [Les variables d'environnement](46_variables_environnement.md)
  (`owl learn env`), et [Les sessions](47_sessions.md) (`owl learn sessions`)
  pour la clé de session (`CléEnv`).
- **Superviser le processus.** L'exécutable reste en écoute jusqu'à son arrêt :
  le confier à un gestionnaire de services du système (service systemd,
  service Windows…) assure son redémarrage et sa journalisation.

### Un exemple concret

En pratique, trois gestes : produire l'exécutable, le lancer comme service, le
placer derrière un reverse-proxy.

1. **Produire** le binaire serveur : `owl-build mon_site`.
2. **Lancer** en écoute locale, sous un gestionnaire de services qui le relance :
   `mon_site --port 8080`.
3. **Exposer** en HTTPS via le reverse-proxy.

Côté nginx, par exemple :

```
server {
    listen 443 ssl;
    server_name exemple.com;
    # ... certificats TLS ...

    location / {
        proxy_pass         http://127.0.0.1:8080;
        proxy_set_header   Host              $host;
        proxy_set_header   X-Forwarded-For   $proxy_add_x_forwarded_for;
        proxy_set_header   X-Forwarded-Proto $scheme;
    }
}
```

Le navigateur parle HTTPS à nginx ; nginx relaie en clair au binaire OWL sur le
port local. L'équivalent existe pour IIS (*Application Request Routing*) et
Apache (`mod_proxy`).

## 7. Pour aller plus loin

| Sujet | Référence |
|---|---|
| Écrire le HTML (`HtmlNœud`), échappement, attributs htmx | [L'atelier HTML](45_atelier_html.md) (`owl learn html`) |
| Services REST, routes, fichiers statiques, lancement du serveur | [Les services REST](40_services_rest.md) (`owl learn rest`) |
| État par visiteur (sessions typées, isolées par cookie) | [Les sessions](47_sessions.md) (`owl learn sessions`) |
| Configuration et secrets par l'environnement | [Les variables d'environnement](46_variables_environnement.md) (`owl learn env`) |
| Packager un exécutable serveur autonome | [Packager une application](43_packaging.md) (`owl learn packaging`) |
