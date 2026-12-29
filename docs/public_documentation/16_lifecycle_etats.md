# Cycle de vie d'un État

Un État produit un **rapport mis en page** — typiquement un PDF.
Contrairement à une Fenêtre, il n'a pas de boucle d'événements
utilisateur : son code s'exécute selon une séquence fixe pilotée par
`iImprimeEtat`, ponctuée de hooks et de sous-blocs où le dev greffe
sa logique.

---

## 1. Anatomie d'une déclaration

```owl
ETAT_Facture est un État
    PROPRIETES
        Format      = formatA4
        Orientation = orientPortrait
        MargeHaut   = 20
        MargeBas    = 20
        MargeGauche = 20
        MargeDroite = 20
    FIN

    intro est un EnTêteDocument
        PROPRIETES
            Hauteur = 40
        FIN
        Trace("entete du document")
    FIN

    ligne est un Corps
        Trace("rendu d'une ligne")
    FIN

    PROCEDURE Lecture()
        // logique métier (boucle d'impression, calculs dérivés, etc.)
    FIN
FIN
```

Le préfixe canon est `ETAT_` (avec le T). Un fichier peut contenir
**plusieurs États**, mais **pas mélanger État et Fenêtre** dans le même
fichier (erreur compile).

### Constructions acceptées dans le body

| Construction | Effet |
|---|---|
| `PROPRIETES ... FIN` | Propriétés racine de l'État (format, marges, ...) |
| `nom est un Type [= expr]` | Variable portée par l'État (init à la 1re impression) |
| `<NOM> est un <TypeBloc>` | Déclaration d'un sous-bloc (cf. §2) |
| `PROCEDURE Filtre/Lecture/Fermeture` | Hook lifecycle (cf. §5) |
| `PROCEDURE` / `FONCTION` quelconque | Helper utilisateur |
| Tout autre statement (`Trace`, appel, `SI`, `POUR`, ...) | Compilé dans l'**event implicite `Ouverture`**, exécuté **une fois**, à la 1re impression |

C'est une différence majeure avec le body de Fenêtre : ici les
instructions au top-level **sont acceptées**, et regroupées dans un
event `Ouverture` implicite.

### Confiner une variable au flux d'init : `LOCAL`

Par défaut, une variable top-level est **portée par l'État** (visible de
ses sous-blocs et procédures par leur nom nu). Pour un temporaire dont
seul le code d'initialisation a besoin — un index de boucle, un
accumulateur — la bascule `LOCAL` la **confine au flux top-level** : elle
n'est alors ni portée par l'État, ni visible des procédures, ni accessible
depuis l'extérieur.

`GLOBAL` et `LOCAL` se posent **seuls sur leur ligne** et basculent le mode
des déclarations qui suivent, jusqu'à la bascule inverse — il n'y a pas de
bloc à refermer. `GLOBAL` rétablit le défaut (variable portée par l'État).
Les deux s'alternent librement.

```owl
ETAT_Ventes est un État
    nbLignes est un entier = 0        // défaut : portée par l'État

    LOCAL
    i est un entier = 0               // confiné au flux d'init
    TANTQUE i < 10
        nbLignes = nbLignes + 1
        i = i + 1
    FIN

    ligne est un Corps
        Trace("lignes : " + nbLignes)
    FIN
FIN
```

Ici `nbLignes` est accessible dans tout l'État ; `i`, confiné, ne l'est pas.

### Contrainte : `Corps` obligatoire

Un État sans bloc `Corps` est refusé à la compilation. C'est le seul
sous-bloc obligatoire ; les cinq autres sont optionnels.

### Contrainte : pas d'ouverture de fenêtre depuis un État

`Ouvre`, `OuvreFille` et `OuvreSoeur` sont **refusés à la compilation**
dans tout code lexicalement contenu dans un `est un État ... FIN` —
body top-level, sous-blocs (`Corps`, `EnTêteDocument`, ...), procédures
réservées (`Lecture`, `Filtre`, `Fermeture`) et helpers utilisateur. Un
État produit un rapport, il n'a pas de boucle d'événements UI ; ces
trois appels n'ont pas de sens dans ce contexte.

---

## 2. Les 6 sous-blocs canoniques

| Bloc | Genre | Rôle |
|---|---|---|
| `EnTêteDocument` | un | Une fois en début de document — titre, période, logo |
| `HautDePage` | un | Une fois par page — numéro de page, titre court |
| `Corps` | un | Contenu principal — **obligatoire** |
| `BasDePage` | un | Une fois par page — date d'impression, footer |
| `FinDeDocument` | une | Une fois en fin de document — totaux, signatures |
| `Itération` | une | Bloc libre, déclenché uniquement par `iImprimeBloc(…)` |

> Le genre grammatical (`un`/`une`) suit l'usage français. Le compilateur
> accepte les deux articles ; choisis celui qui sonne juste.

Chaque sous-bloc peut contenir :
- Un bloc `PROPRIETES ... FIN` (cf. §9)
- Du **code OWL** dans son body, exécuté à chaque rendu du bloc
- Des **contrôles WYSIWYG** (libellés, images) déclarés comme dans une
  Fenêtre, en positionnement absolu

```owl
totaux est une FinDeDocument
    PROPRIETES
        Hauteur = 30
    FIN
    nMontantTotal = CalculeTotal()
    LIB_Total..Libellé = "Total : " + nMontantTotal
FIN
```

> **À noter** : une propriété déclarée comme une **expression dans `PROPRIETES`**
> (ex. `Libellé = "Total : " + n`) se **ré-évalue à chaque rendu du bloc**, avec
> la valeur courante des variables qu'elle référence. Un même bloc imprimé N fois
> (boucle `iImprimeBloc`, rendu automatique du Corps) affiche donc N valeurs
> distinctes si l'expression en dépend. Une propriété **littérale** (`Libellé =
> "Fixe"`) reste identique à chaque rendu. L'affectation impérative par **code
> dans le body** (`LIB_Total..Libellé = …`, comme ci-dessus) demeure disponible
> et **prime** sur l'expression `PROPRIETES` : quand les deux coexistent sur le
> même contrôle, la valeur affectée par code l'emporte.

### Bandes de rupture

Au-delà des six sous-blocs canoniques, un État peut déclarer des **bandes de
rupture** — `DébutDeRupture` et `FinDeRupture` — pour regrouper des
enregistrements consécutifs et encadrer chaque groupe (titre, sous-total).
Elles se déclarent à plat, comme les autres sous-blocs, et portent un nom de
rupture. Mécanique détaillée en §6bis.

---

## 3. Imprimer un État

L'impression demande **trois étapes** :

```owl
iDestination(iPDFGénérique, "/tmp/facture.pdf")
bOK est un booléen = iImprimeEtat(ETAT_Facture)
iFinImprime()
```

- `iDestination` ouvre la sortie PDF.
- `iImprimeEtat(ETAT_X [, p1, p2, ...])` lance la séquence (cf. §4).
  Retourne `Vrai` si l'impression a réussi.
- `iFinImprime()` finalise le PDF.

Appeler `iImprimeEtat` sans `iDestination` préalable produit une erreur
runtime.

### Aperçu à l'écran : le visualisateur de rapports

`iDestination(iVisualisateur)` dirige l'impression suivante vers une
**fenêtre d'aperçu à l'écran**, au lieu d'un fichier PDF ou d'une
imprimante. Les pages rendues y sont **empilées**, avec **navigation**
page à page, **zoom**, et des actions d'**impression** et d'**export PDF**
accessibles depuis la fenêtre.

```owl
iDestination(iVisualisateur, i100, "Aperçu facture")
iImprimeEtat(ETAT_Facture)
iFinImprime()
```

La séquence reste la même (`iDestination` → `iImprimeEtat` →
`iFinImprime`) ; seule la destination change. Après `iFinImprime`, la
fenêtre de visualisation s'affiche avec les pages produites.

Au-delà de la destination, l'appel accepte des paramètres optionnels qui
règlent l'apparence de la fenêtre :

| Paramètre | Rôle |
|---|---|
| `zoom` | Zoom initial : un préréglage (`i100`, `iapZoomLargeurPage`, `iPage`, `iZoomDéfaut`) ou un pourcentage de `10` à `999` |
| `titre` | Titre de la fenêtre de visualisation |
| `boutons` | Booléen — `Faux` masque la barre de boutons |
| `positionX`, `positionY` | Position de la fenêtre en pixels |
| `largeur`, `hauteur` | Taille de la fenêtre en pixels |

Sans dimensions fournies, la fenêtre s'ouvre **maximisée**.

---

## 4. Séquence d'exécution

L'ordre réel d'exécution dans `iImprimeEtat`, pour un contenu
qui tient sur une seule page :

```
1.  Injection des paramètres (si est un État(p1, p2, ...))
2.  Application des PROPRIETES (Format, Orientation, marges)
3.  Event Ouverture (= code top-level du body, hors déclarations) — 1re impression uniquement
4.  Initialisation de chaque contrôle WYSIWYG des sous-blocs
5.  EnTêteDocument
6.  HautDePage
7.  PROCEDURE Lecture       (1 fois)
8.  PROCEDURE Filtre        (1 fois)
9.  Corps                   (1 fois, en plus des iImprimeBloc dans Lecture)
10. FinDeDocument
11. BasDePage
12. PROCEDURE Fermeture
```

Six points à noter :

- **`Lecture` est appelé avant `Filtre`**, dans l'ordre indiqué.
- **Les hooks `Lecture` et `Filtre` sont des slots 1×**. Aucune boucle
  automatique sur une source de données — c'est au dev de produire
  l'itération (cf. §6).
- **`Corps` est rendu 1 fois automatiquement** après `Filtre`,
  **en plus** des appels manuels à `iImprimeBloc("Corps")` faits depuis
  `Lecture`. Si tu boucles N fois sur Corps dans Lecture, tu obtiens
  **N+1** rendus.
- **`BasDePage` est imprimé à chaque fin de page**. Avec `iSautePage`
  (§7), la séquence devient : `BasDePage` → page break → `HautDePage`.
  Un `BasDePage` final est aussi imprimé après `FinDeDocument`.
- **La pagination est automatique**. Une bande répétable (`Corps`,
  `Itération`) qui déborderait le bas de la zone utile déclenche un saut
  de page **avant** son rendu (`BasDePage` → nouvelle page →
  `HautDePage`), la hauteur du `BasDePage` étant réservée. Un rapport
  s'étale donc sur plusieurs pages sans aucun `iSautePage` manuel. Les
  bandes structurelles (`HautDePage`/`BasDePage`/`EnTêteDocument`/
  `FinDeDocument`) ne déclenchent jamais ce saut.
- **Les ruptures s'évaluent avant chaque rendu du `Corps`**. Si l'État
  déclare des bandes de rupture (§6bis), leur hook `ValeurDeRupture` est
  évalué juste avant chaque rendu du `Corps` ; un changement intercale la
  `FinDeRupture` du groupe sortant puis la `DébutDeRupture` du groupe entrant,
  autour du `Corps`.

---

## 5. Hooks lifecycle : `Filtre`, `Lecture`, `Fermeture`

Trois procédures réservées que le runtime appelle à des points fixes
de la séquence ci-dessus :

| Procédure | Appelée | Sémantique runtime actuelle |
|---|---|---|
| `Lecture()` (alias `Read`) | Étape 7 | Place canon pour la **boucle d'itération** + calculs dérivés |
| `Filtre()` (alias `Filter`) | Étape 8 | Renvoie un booléen — **valeur de retour non consommée** |
| `Fermeture()` (alias `Closing`) | Étape 12 | Cleanup final. Ne peut rien annuler |

> **`Filtre` n'agit pas comme un filtre actif.** La procédure est
> appelée à l'étape 8 et son retour est ignoré : retourner `Faux` ne
> saute pas l'enregistrement. Pour filtrer effectivement, conditionner
> manuellement l'appel à `iImprimeBloc("Corps")` dans `Lecture`.

---

## 6. Itération manuelle : `iImprimeBloc`

Pour produire un rapport à N lignes, le dev gère sa propre boucle dans
`Lecture` (ou ailleurs), et appelle `iImprimeBloc("nom_du_bloc")` à
chaque tour. La cible est résolue par **nom de bande utilisateur** ou, à
défaut, par **nom de genre canon**. Elle peut donc être :

- Un sous-bloc canon désigné par son genre (`"Corps"`/`"Body"`,
  `"EnTêteDocument"`/`"DocumentHeader"`, ...) — réimprimé, quel que soit le
  nom utilisateur de la bande (une bande `ligne est un Corps` répond à
  `iImprimeBloc("Corps")`)
- N'importe quelle bande désignée par son nom utilisateur exact
  (`iImprimeBloc("ligne")`) — prioritaire sur la résolution par genre
- Un bloc `Itération` nommé — imprimé à la demande

Le match exact par nom utilisateur est toujours tenté en premier. La
résolution par genre canon ne concerne que les bandes « uniques » de l'État
(`Corps`, `EnTêteDocument`, `HautDePage`, `BasDePage`, `FinDeDocument`) :
les bandes de rupture et les blocs `Itération`, qui peuvent coexister en
plusieurs exemplaires, restent accessibles par leur nom seul.

```owl
nLigneCourante est un entier = 0

ETAT_Liste est un État
    ligne est un Corps
        Trace("ligne " + nLigneCourante)
    FIN

    PROCEDURE Lecture()
        // 4 itérations explicites + 1 rendu automatique de Corps = 5 lignes
        POUR i = 1 A 4
            nLigneCourante = i
            iImprimeBloc("ligne")
        FIN
        nLigneCourante = 5     // pour le rendu automatique final
    FIN
FIN
```

Plusieurs blocs `Itération` peuvent coexister avec des noms distincts —
utile pour des récaps intermédiaires, séparateurs, encarts
conditionnels.

`iImprimeBloc` appelé hors d'un État en cours d'impression renvoie
`Faux` et ne fait rien.

---

## 6bis. Bandes de rupture

Une **rupture** regroupe des enregistrements consécutifs partageant une même
clé — une ville, une catégorie, un mois — et encadre chaque groupe de bandes
dédiées. Deux bandes supplémentaires, déclarées à plat dans le body comme les
autres sous-blocs :

| Bande | Genre | Rôle |
|---|---|---|
| `DébutDeRupture` | un | Imprimée **avant** le premier `Corps` d'un groupe — titre de groupe |
| `FinDeRupture` | une | Imprimée **après** le dernier `Corps` d'un groupe — sous-total |

Chaque bande porte un **nom de rupture** (littéral chaîne) qui suit sa
déclaration :

```owl
debVille est un DébutDeRupture "Ville"
finVille est une FinDeRupture "Ville"
```

Les bandes ne sont **pas imbriquées lexicalement** : elles sont déclarées
côte à côte, sœurs du `Corps`. C'est le runtime qui les place autour du
`Corps` au moment du rendu.

### Déclencher la rupture : le hook `ValeurDeRupture`

Une rupture est pilotée **par code**, via une procédure réservée portée par
la bande `DébutDeRupture` (ou par la `FinDeRupture` si aucun début n'est
déclaré) :

```owl
PROCEDURE ValeurDeRupture() : booléen
```

Elle renvoie `Vrai` pour déclencher une rupture à l'enregistrement courant :
le dev compare lui-même sa clé courante à la précédente et renvoie `Vrai` au
changement. Le moteur évalue ce hook **avant chaque rendu du `Corps`** — aussi
bien chaque `iImprimeBloc("...")` ciblant le `Corps` que le rendu automatique
final (cf. §4). Sur `Vrai`, il imprime la `FinDeRupture` du groupe qui se
termine, puis la `DébutDeRupture` du groupe qui commence. À `iFinImprime`, les
`FinDeRupture` encore en attente se vident.

### Combien de bandes, et appariement

- **Au moins une** des deux bandes par rupture ; la paire n'est pas imposée.
  Un `DébutDeRupture` seul donne un titre de groupe sans sous-total ; une
  `FinDeRupture` seule donne un sous-total sans titre.
- Les deux bandes d'une même rupture **s'apparient par leur nom** : `"Ville"`
  d'un côté retrouve `"Ville"` de l'autre.

### Imbrication : l'ordre de déclaration

Un État peut porter plusieurs ruptures. L'**ordre de déclaration** fixe
l'imbrication : la **première déclarée est la plus externe**. Quand une
rupture externe change, le runtime **ferme** d'abord les ruptures internes
(du plus interne vers le plus externe), puis les **rouvre** (du plus externe
vers le plus interne).

### Erreurs de compilation

- Une rupture sans aucun hook `ValeurDeRupture()` est refusée : le moteur ne
  saurait pas quand la déclencher.
- Un hook `ValeurDeRupture()` qui ne renvoie pas un booléen est refusé.

### Exemple : un état groupé par ville

```owl
ETAT_Ventes est un État
    sVilleCourante est une chaîne = ""
    sVillePrec     est une chaîne = ""
    sArticle       est une chaîne = ""

    titreVille est un DébutDeRupture "Ville"
        PROCEDURE ValeurDeRupture() : booléen
            RENVOYER sVilleCourante <> sVillePrec
        FIN
        Trace("=== Ville : " + sVilleCourante + " ===")
        sVillePrec = sVilleCourante
    FIN

    ligne est un Corps
        Trace("  " + sArticle)
    FIN

    sousTotal est une FinDeRupture "Ville"
        Trace("--- Fin du groupe " + sVillePrec + " ---")
    FIN

    PROCEDURE Lecture()
        sVilleCourante = "Paris"
        sArticle = "Stylo"
        iImprimeBloc("ligne")
        sArticle = "Cahier"
        iImprimeBloc("ligne")

        sVilleCourante = "Lyon"
        sArticle = "Gomme"
        iImprimeBloc("ligne")
    FIN
FIN
```

À chaque `iImprimeBloc("ligne")`, `ValeurDeRupture` compare la ville courante
à la précédente. Au changement, la `FinDeRupture` du groupe sortant puis la
`DébutDeRupture` du groupe entrant s'intercalent autour du `Corps`. Le dernier
groupe est refermé par sa `FinDeRupture` à `iFinImprime`.

---

## 6ter. Champs calculés

Un **champ calculé** affiche un agrégat — somme, compteur ou moyenne —
accumulé sur les `Corps` réellement imprimés. Il ne demande pas de type de
champ dédié : l'agrégat se lit via la native `iCalcul`, posée dans le
libellé d'une bande (ou dans toute expression du body).

```owl
iCalcul(<opération> est un etatCalcul [, <champ>])
```

- `<opération>` est une valeur de l'énumération `etatCalcul` : elle porte
  à la fois **l'opération** (somme, compteur, moyenne) et **la portée**
  (rupture ou total).
- `<champ>` est la **référence nue** d'un contrôle du `Corps` dont la
  valeur est agrégée. Il est **inutile pour les compteurs** (qui comptent
  des lignes, pas une valeur).

### Les six opérations

| Valeur | Opération | Portée |
|---|---|---|
| `calcSommeRupture` | Somme | Sous-total du groupe courant |
| `calcSommeTotale` | Somme | Total général du document |
| `calcCompteurRupture` | Compteur | Nombre de lignes du groupe courant |
| `calcCompteurTotal` | Compteur | Nombre de lignes du document |
| `calcMoyenneRupture` | Moyenne | Moyenne du groupe courant |
| `calcMoyenneTotale` | Moyenne | Moyenne sur tout le document |

### Ce qui est agrégé, et quand

La valeur agrégée est celle d'un **contrôle du `Corps`**, capturée **à
chaque impression du `Corps`**. Une valeur non numérique compte pour `0`.
L'accumulateur est **propre à chaque site d'appel** : deux `iCalcul` sur le
même champ — l'un en sous-total, l'autre en total — sont indépendants.

### Portée : rupture vs total

- **`…Rupture`** : sous-total du groupe. L'accumulateur est **remis à zéro
  à chaque rupture** ; la bande de rupture où il est lu identifie la
  rupture concernée.
- **`…Totale` / `…Total`** : total général. L'accumulateur **n'est jamais
  remis à zéro** et cumule sur tout le document.

### Placement

Une opération `…Rupture` doit être lue depuis une **bande de rupture**
(`DébutDeRupture` ou `FinDeRupture`, cf. §6bis). Lue ailleurs — par exemple
dans `FinDeDocument` —, elle est **refusée à la compilation** : le moteur
n'aurait aucun moment où réinitialiser l'accumulateur. Les opérations
`…Totale` / `…Total` se lisent partout.

### Exemple : sous-totaux par ville + total général

```owl
ETAT_Ventes est un État
    sVilleCourante est une chaîne = ""
    sVillePrec     est une chaîne = ""
    rMontantLigne  est un réel    = 0

    debVille est un DébutDeRupture "Ville"
        PROCEDURE ValeurDeRupture() : booléen
            RENVOYER sVilleCourante <> sVillePrec
        FIN
        sVillePrec = sVilleCourante
    FIN

    ligne est un Corps
        LIG_Montant est un Champ Libellé
            PROPRIETES
                X       = 0
                Y       = 0
                Largeur = 40
                Hauteur = 6
            FIN
        FIN
        LIG_Montant..Libellé = rMontantLigne
    FIN

    finVille est une FinDeRupture "Ville"
        LIB_SousTotal est un Champ Libellé
            PROPRIETES
                X       = 0
                Y       = 10
                Largeur = 80
                Hauteur = 6
            FIN
        FIN
        rSomme  est un réel   = iCalcul(calcSommeRupture, LIG_Montant)
        nLignes est un entier = iCalcul(calcCompteurRupture)
        LIB_SousTotal..Libellé = "Sous-total " + sVillePrec + " : " + rSomme + " (" + nLignes + " lignes)"
    FIN

    totalDoc est une FinDeDocument
        LIB_Total est un Champ Libellé
            PROPRIETES
                X       = 0
                Y       = 0
                Largeur = 80
                Hauteur = 6
            FIN
        FIN
        LIB_Total..Libellé = "Total général : " + iCalcul(calcSommeTotale, LIG_Montant)
    FIN

    PROCEDURE Lecture()
        sVilleCourante = "Paris"
        rMontantLigne  = 100
        iImprimeBloc("ligne")
        rMontantLigne = 50
        iImprimeBloc("ligne")

        sVilleCourante = "Lyon"
        rMontantLigne  = 30
        iImprimeBloc("ligne")
        rMontantLigne = 20   // dernière ligne : captée par le rendu automatique final
    FIN
FIN
```

Chaque `FinDeRupture "Ville"` affiche le sous-total du groupe qui se
termine et son nombre de lignes, puis l'accumulateur de rupture repart de
zéro pour la ville suivante. `FinDeDocument` affiche le total général,
jamais réinitialisé.

---

## 7. Sauts de page : automatique et manuel

**Automatique (par défaut)** : une bande répétable (`Corps`, `Itération`)
qui déborde le bas de la zone utile est reportée sur une nouvelle page
(cf. §4). Un rapport long se pagine donc seul, sans code.

**Manuel** : `iSautePage()` force un saut de page à un point précis,
indépendamment de tout débordement. Le runtime imprime `BasDePage`, ouvre
une nouvelle page, et imprime `HautDePage` sur cette nouvelle page.

```owl
PROCEDURE Lecture()
    POUR i = 1 A 3
        iImprimeBloc("ligne")
        SI i < 3 ALORS iSautePage()
    FIN
FIN
```

La propriété `SautDePageApresBloc = Vrai` sur un sous-bloc déclenche
le même mécanisme automatiquement après son rendu (cf. §9).

---

## 8. Paramètres d'État

Une déclaration peut prendre des paramètres typés ; ils sont accessibles
comme **globales** dans tout le code de l'État (sous-blocs et
procédures) :

```owl
ETAT_Facture est un État(sClient est une chaîne, mMontant est un réel)
    intro est un EnTêteDocument
        Trace("Client : " + sClient)
    FIN
    ligne est un Corps
        Trace("Montant : " + mMontant)
    FIN
FIN

iDestination(iPDFGénérique, "/tmp/f.pdf")
iImprimeEtat(ETAT_Facture, "Alice", 1499.99)
iFinImprime()
```

Les valeurs passées à `iImprimeEtat` sont injectées dans les globales
correspondantes **au début de la séquence** (étape 1), avant
`Ouverture`.

---

## 9. Propriétés

### Au niveau racine de l'État

| Propriété | Type | Valeurs |
|---|---|---|
| `Format` | enum | `formatA4` (défaut), `formatA3`, `formatA5`, `formatLetter`, `formatLegal` |
| `Orientation` | enum | `orientPortrait` (défaut), `orientPaysage` |
| `MargeHaut`, `MargeBas`, `MargeGauche`, `MargeDroite` | entier (mm) | — |
| `ImageFond` | chaîne (chemin) | Image de fond du formulaire, rendue plein-page sous les champs. Vide (défaut) = aucun fond. |
| `ImageFondImprimée` | booléen | `Faux` (défaut) = le fond n'est pas émis (cas d'une impression sur papier déjà pré-imprimé) ; `Vrai` = fond inclus dans la sortie. |

### Au niveau de chaque sous-bloc

| Propriété | Type | Effet |
|---|---|---|
| `Hauteur` | entier (mm) | Hauteur réservée |
| `Visible` | booléen (défaut Vrai) | Faux → bloc skippé à l'impression |
| `CouleurFond` | couleur | Fond du bloc |
| `Sécable` | booléen | Peut être coupé entre deux pages |
| `SautDePageApresBloc` | booléen | Saut de page automatique après ce bloc |

Les bandes de rupture (`DébutDeRupture`, `FinDeRupture`, cf. §6bis) acceptent
les mêmes propriétés de sous-bloc.

---

## 10. Différences principales avec Fenêtre

| Aspect | Fenêtre | État |
|---|---|---|
| Boucle d'événements | Oui (clic, focus, ...) | Aucune — séquence linéaire d'impression |
| Code top-level body | Rejeté | Accepté → compilé en event `Ouverture` |
| Hook équivalent à `FinInitialisation` | Oui (`FinInitialisation`) | Non. L'event `Ouverture` joue ce rôle |
| Plusieurs déclarations / fichier | Non (1 Fenêtre par fichier) | Oui |
| Mix Fenêtre + État dans un fichier | Interdit | Interdit |
| `Ouvre` / `OuvreFille` / `OuvreSoeur` | Légitime (ouverture d'une autre fenêtre) | Refusé compile-time |
| Annulation possible | `AutorisationFermeture` | Aucun mécanisme |

---

## 10bis. `MoiMême` dans un État

Le mot-clé `MoiMême` (alias EN `MySelf`) fonctionne aussi dans les
sous-blocs et top-levels d'État, avec une sémantique strictement
analogue à celle des fenêtres (cf. `15_lifecycle_champs.md` §7bis) :

- **Top-level d'un sous-champ** d'État (code de niveau 0 dans le body
  du champ, hors `PROCEDURE`) : `MoiMême` désigne le sous-champ
  courant. `MoiMême..Libellé = "..."` y est équivalent à
  `LIB_X..Libellé = "..."`.
- **Top-level de l'État** (code de niveau 0, équivalent compilé de
  `Ouverture`) et hooks `Lecture` / `Filtre` / `Fermeture` :
  `MoiMême` référence l'État lui-même. L'accès à des propriétés
  via `MoiMême..Prop` y est réservé pour une version ultérieure ;
  pour l'instant, lire et écrire les paramètres et propriétés par
  leur nom direct.

`MoiMême` s'hérite le long de la chaîne d'appel : une procédure
appelée depuis un top-level sous-champ voit le même `MoiMême` que
son appelant.

---

## 11. Pièges courants

- **Filtre ne filtre pas**. Le retour de `Filtre` n'est pas consommé
  par le runtime actuel. Pour filtrer effectivement, tester la
  condition et appeler `iImprimeBloc` conditionnellement dans `Lecture`.
- **Pas de boucle automatique sur les données**. `Corps` est appelé
  une seule fois par défaut. Pour N lignes, boucler dans `Lecture`
  avec `iImprimeBloc("Corps")` (ou via `iSautePage` entre les pages).
- **Corps tire N+1 fois si tu boucles N fois dans Lecture**. Le rendu
  automatique de `Corps` à l'étape 9 s'ajoute aux appels manuels
  faits depuis `Lecture`. Si tu veux exactement N rendus, n'appelle
  pas `iImprimeBloc("Corps")` la dernière fois — laisse le rendu
  automatique le faire.
- **`iImprimeEtat` sans `iDestination` au préalable** → erreur runtime.
  Toujours `iDestination(...)`, puis `iImprimeEtat`, puis
  `iFinImprime()`.
- **Bloc `Corps` absent** → erreur compile. C'est le seul sous-bloc
  obligatoire.
- **Rupture sans hook `ValeurDeRupture`** → erreur compile. Chaque rupture
  doit déclarer comment se déclencher (sur le `DébutDeRupture`, ou à défaut
  sur la `FinDeRupture`). Un hook qui ne renvoie pas un booléen est refusé.
- **Variables top-level body**. Elles sont **portées par l'État**
  (pas globales du programme) et initialisées à la **1re impression**
  uniquement ; leur valeur **persiste** ensuite d'une impression à la
  suivante. Le top-level (`Ouverture`) ne rejoue pas aux impressions
  suivantes : le réinitialiser là ne rafraîchit rien au-delà de la
  première. Pour repartir d'un état frais à chaque impression,
  réinitialiser dans un hook rejoué à chaque impression, par exemple
  `Lecture`.

---

## Pour aller plus loin

| Sujet | Fiche |
|---|---|
| Aperçu général du langage | `00_apercu_du_langage.md` |
| Contrôle de flux | `03_controle_de_flux.md` |
| Cycle de vie d'une Fenêtre | `15_lifecycle_champs.md` |
| Conventions de code | `10_conventions_de_code.md` |
