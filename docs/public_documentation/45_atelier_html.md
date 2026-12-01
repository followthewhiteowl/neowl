# Atelier HTML — écrire du HTML côté serveur

Le type **`HtmlNœud`** (`HtmlNode`) est l'atelier d'écriture du HTML rendu côté
serveur. Il complète la couche de service (`ServiceREST`, cf. `40_services_rest.md`) :
là où `ServiceREST` répond aux requêtes, `HtmlNœud` construit le HTML renvoyé —
**échappé par défaut** (protection XSS) et **bien formé par construction**.

Un `HtmlNœud` remplace la concaténation de chaînes, qui n'échappe rien et ne
garantit aucune structure.

## Le type `HtmlNœud`

Un nœud d'arbre HTML a trois champs :

```owl
monNœud est un HtmlNœud = {
	Balise    = p
	Attributs = {"class": "intro"}
	Enfants   = ["Bonjour le monde"]
}
```

- **`Balise`** — le nom de la balise. Une valeur de l'énumération `baliseHTML`
  (les 113 balises HTML5 : `div`, `span`, `ul`, `li`, `a`, `img`, `button`…) **ou**
  une chaîne libre pour un composant web personnalisé (`Balise = "mon-widget"`).
- **`Attributs`** — une table clé → valeur des attributs. Les clés sont écrites
  telles quelles entre guillemets (`{"class": "x", "href": "/y", "hx-post": "/z",
  "data-id": "7"}`).
- **`Enfants`** — le contenu du nœud.

## Un enfant : un nœud ou du texte

Un enfant est de **deux natures** : soit un autre `HtmlNœud` (un élément), soit une
**chaîne** (du texte, **échappé**). Un `tableau` est simplement une liste de ces
deux-là, aplatie — pratique pour poser le résultat d'une boucle. Le modèle est
récursif : un arbre HTML est fait de nœuds dont les enfants sont des nœuds ou du
texte, jusqu'en bas.

```owl
// <p>Bonjour <b>Alice</b>, bienvenue.</p>
accueil est un HtmlNœud = {
	Balise  = p
	Enfants = [ "Bonjour ", { Balise = b, Enfants = ["Alice"] }, ", bienvenue." ]
}
```

Texte et éléments s'entremêlent librement dans `Enfants`.

Un tableau `Enfants` un peu long s'écrit sur plusieurs lignes en terminant chaque ligne
par `...` après la virgule — le premier élément reste sur la ligne du `[` (un `[` seul en
fin de ligne ouvre une chaîne multi-ligne, pas un tableau) :

```owl
menu est un HtmlNœud = {Balise = ul, Enfants = [{Balise = li, Enfants = ["Accueil"]}, ...
		{Balise = li, Enfants = ["Profil"]}, ...
		{Balise = li, Enfants = ["Déconnexion"]}]}
```

## Échappement par défaut

Toute chaîne enfant est **échappée** à la restitution : `<`, `>`, `&` deviennent
`&lt;`, `&gt;`, `&amp;` ; les valeurs d'attribut échappent aussi `"`. Une donnée
venue d'une requête ne peut donc pas injecter de balise — la faille XSS est fermée
par construction.

```owl
// Enfants = ["<script>alert(1)</script>"]  →  rendu : &lt;script&gt;alert(1)&lt;/script&gt;
```

## Restituer l'arbre

`HtmlNœudVersChaîne(nœud)` (`HtmlNodeToString`) transforme l'arbre en chaîne HTML.
Dans un handler de `ServiceREST`, l'affectation d'un `HtmlNœud` au corps de réponse
le **restitue automatiquement**, avec un `Content-Type: text/html` par défaut :

```owl
PROCEDURE surRequête()
	MoiMême..Réponse..Corps = { Balise = h1, Enfants = ["Oracle IT"] }
	// corps servi : <h1>Oracle IT</h1>, Content-Type text/html
FIN
```

## Composants et itération

Un **composant** est une procédure qui renvoie un `HtmlNœud` (ou un
`tableau de HtmlNœud` pour un fragment multi-racines). L'itération se fait avec
`Transforme` :

```owl
PROCEDURE ligneClient(c est un Client) : HtmlNœud
	RENVOYER { Balise = li, Enfants = [c.Nom] }
FIN

PROCEDURE listeClients(clients est un tableau de Client) : HtmlNœud
	RENVOYER { Balise = ul, Attributs = {"class": "clients"},
	           Enfants = Transforme(clients, ligneClient) }
FIN
```

Un fragment sans balise enveloppante (plusieurs éléments racine à insérer, cas
courant avec un rendu partiel) s'exprime par un simple `tableau de HtmlNœud`.

Pour assembler un arbre par étapes, `Ajoute` ajoute un enfant et se chaîne —
pratique quand les enfants arrivent de plusieurs sources :

```owl
conteneur est un HtmlNœud = { Balise = ul, Enfants = [] }
conteneur..Enfants.Ajoute(premierItem).Ajoute(secondItem)
```

## Garanties et règles de restitution

- **Balises vides** — les 13 balises sans contenu (`img`, `input`, `br`, `hr`,
  `meta`, `link`, `base`, `area`, `col`, `embed`, `source`, `track`, `wbr`)
  **refusent les enfants à la compilation** : `{ Balise = img, Enfants = ["x"] }`
  est une erreur, pas un silence.
- **Attributs booléens** — une valeur booléenne rend l'attribut nu si vrai, l'omet
  si faux : `{ Balise = input, Attributs = {"type": "checkbox", "checked": Vrai} }`
  → `<input type="checkbox" checked>`.
- **`<script>` et `<style>`** — leur contenu est du JavaScript/CSS, pas du HTML : il
  n'est **pas** échappé.
- **Document complet** — un nœud racine `html` émet automatiquement le
  `<!DOCTYPE html>` en tête. Un fragment (racine ≠ `html`) n'en émet pas.

## Attributs HTMX

Les attributs `hx-*` et `data-*` sont de simples entrées de la table `Attributs` —
aucune surface dédiée :

```owl
// <button hx-post="/compteur/incr" hx-target="#valeur">+1</button>
bouton est un HtmlNœud = {
	Balise    = button
	Attributs = {"hx-post": "/compteur/incr", "hx-target": "#valeur"}
	Enfants   = ["+1"]
}
```

## Frontière

L'atelier produit la **structure HTML** et les attributs. Le CSS est écrit à part
et servi en fichiers statiques ; HTMX est une bibliothèque cliente servie elle
aussi en statique. L'atelier ne compile ni ne regroupe d'assets.

---

## Pour aller plus loin

| Sujet | Chapitre |
|---|---|
| Services REST, routes, HTMX | `40_services_rest.md` |
| Tables clé → valeur | `30_tableaux_associatifs.md` |
| Initialisation littérale `{ ... }` | `17_init_litterale.md` |
