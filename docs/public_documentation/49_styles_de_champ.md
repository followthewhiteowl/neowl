# Styles de champ

L'apparence d'un champ visuel se décrit avec un **objet de style typé**. Chaque
famille de champ a son propre type — `styleSaisie` pour une zone de saisie,
`styleTable` pour un tableau, `styleAgenda` pour un Champ Agenda,
`stylePlanning` pour un Champ Planning, et ainsi de suite.
Le type expose, de façon explicite et vérifiée à la compilation, les seules
propriétés que ce champ sait rendre : pas de dictionnaire libre, pas de clé
inventée silencieusement ignorée.

Ce chapitre décrit le modèle commun (déclaration, réglage, application, relecture,
états visuels), les briques partagées par tous les champs, puis la référence
type par type.

## 1. Un style est un objet

Un style se manipule comme n'importe quel objet composé : une variable typée,
des sous-objets imbriqués, un accès aux propriétés par le double point `..`.

```owl
STY_Fiche est un styleSaisie
STY_Fiche..ZoneSaisie..CouleurFond = BleuPastel
STY_Fiche..ZoneSaisie..Police..Gras = Vrai
```

La structure est figée par le type : `styleSaisie` possède exactement trois
sous-éléments (`ZoneSaisie`, `Libellé`, `CadreExtérieur`). Écrire
`STY_Fiche..Bidule = 1` ne compile pas — le champ `Bidule` n'existe pas sur ce
type. C'est la garantie déterministe du langage appliquée à l'habillage.

## 2. Les quatre gestes

Travailler un style suit toujours la même séquence.

**Déclarer** une variable de style :

```owl
STY_Fiche est un styleSaisie
```

**Régler** les propriétés voulues, en descendant dans les sous-éléments avec
`..` :

```owl
STY_Fiche..CadreExtérieur..CouleurFond = Blanc
STY_Fiche..CadreExtérieur..Cadre..Épaisseur = 1
STY_Fiche..ZoneSaisie..Couleur = GrisFoncé
```

**Appliquer** le style au champ, par affectation à sa propriété `Style` :

```owl
SAI_Nom..Style = STY_Fiche
```

**Relire** (ou retoucher après coup) à travers le champ : la propriété `Style`
du champ est relisible et modifiable sous-élément par sous-élément.

```owl
SAI_Nom..Style..ZoneSaisie..Couleur = Rouge
coul est un entier = SAI_Nom..Style..ZoneSaisie..Couleur
```

Une propriété non réglée garde le défaut du type (voir la section 3) : il n'est
jamais nécessaire de tout renseigner, seulement ce que l'on veut changer.

## 3. Couleurs, sentinelles et unités

Les propriétés de couleur sont des entiers au format `Couleur` (voir le chapitre
`29_couleurs.md`) : constante nommée (`Rouge`, `BleuPastel`, …), littéral
`Couleur`, ou résultat d'une fonction de couleur. Les longueurs (retraits,
épaisseurs, arrondis, décalages, hauteurs) sont en **pixels**, les tailles de
police en **points typographiques**, les bornes horaires de l'agenda en
**minutes depuis minuit**.

Deux conventions de « valeur non posée » reviennent partout :

- `CouleurFond = -1` signifie **pas de fond** (transparent) ; une couleur de
  texte vaut `0` (noir) par défaut.
- Sur les champs composites récents (agenda, kanban, calendrier, menu, onglet),
  **chaque** feuille vaut `-1` par défaut et signifie « laisser le défaut du
  thème » : seules les feuilles explicitement posées surchargent l'apparence
  d'origine.

## 4. États visuels : `..Etats[...]`

Les sous-éléments interactifs portent un membre `Etats`, indexé par une valeur
d'état entre crochets. Chaque état est un style plat qui surcharge ponctuellement
l'apparence de base au passage souris, à la prise de focus, etc.

```owl
STY_Bouton est un styleBouton
STY_Bouton..CadreExtérieur..CouleurFond = BleuPastel
STY_Bouton..CadreExtérieur..Etats[survol]..CouleurFond = Bleu
STY_Bouton..CadreExtérieur..Etats[appuyé]..CouleurFond = BleuFoncé
```

Les états disponibles dépendent du sous-élément : une zone de saisie expose
`survol`, `focus`, `grisé`, `lectureSeule` ; un bouton expose `survol`,
`appuyé`, `focus`, `grisé` ; une languette d'onglet ou une surface de menu
n'expose que `survol`. Un état non pertinent pour un sous-élément n'est pas
proposé par le type. La chaîne s'arrête à l'état : `..Etats[survol]..Etats[...]`
n'existe pas.

## 5. Briques partagées

Plusieurs sous-objets reviennent dans de nombreux styles. Les connaître une fois
suffit : ils se règlent partout de la même façon.

### `Police`

Descripteur de police, imbriqué dans toute brique de texte (`..Police`).

| Propriété | Forme EN | Type | Rôle |
|---|---|---|---|
| `Nom` | `Name` | `chaîne` | Nom de la famille de police. Chaîne libre (ex : "Arial") ou constante `iPolice*` (`iPoliceLiberationSans`, `iPoliceArial`, …). |
| `Taille` | `Size` | `entier` | Taille en points typographiques (positif). |
| `Gras` | `Bold` | `booléen` | Vrai = poids gras. |
| `Italique` | `Italic` | `booléen` | Vrai = inclinaison italique. |
| `Souligné` | `Underlined` | `booléen` | Vrai = soulignement du texte. |
| `Barré` | `StrikeOut` | `booléen` | Vrai = texte barré. |
| `Couleur` | `Color` | `entier` | Couleur du texte (format `Couleur` ; 0 = noir). |

### `Cadre`

Descripteur de cadre complet : couleur, épaisseur, arrondi, choix des bords, plus
le détail par coin et par bord.

| Propriété | Forme EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur du cadre (format `Couleur` ; 0 = noir). |
| `Epaisseur` | `Thickness` | `entier` | Épaisseur du cadre en pixels (0 = cadre invisible). |
| `Trait` | `LineStyle` | `entier` | Style du trait (`TraitContinu`, `TraitTiret`, `TraitPointillé`, …). |
| `Arrondi` | `CornerRadius` | `entier` | Rayon d'arrondi des coins en pixels (0 = coins droits). |
| `Bords` | `Edges` | `entier` | Combinaison de bords (`BordAucun`, `BordTous` par défaut, ou combinaison des bords individuels). |
| `CoinHautGauche` | `TopLeftCorner` | `Coin` | Sous-objet : taille du coin haut-gauche (`Largeur`, `Hauteur`). |
| `CoinHautDroite` | `TopRightCorner` | `Coin` | Sous-objet : taille du coin haut-droite. |
| `CoinBasGauche` | `BottomLeftCorner` | `Coin` | Sous-objet : taille du coin bas-gauche. |
| `CoinBasDroite` | `BottomRightCorner` | `Coin` | Sous-objet : taille du coin bas-droite. |
| `TraitHaut` | `BorderTop` | `Trait` | Sous-objet : trait du bord haut (`Couleur`, `Epaisseur`, `Type`). |
| `TraitBas` | `BorderBottom` | `Trait` | Sous-objet : trait du bord bas. |
| `TraitGauche` | `BorderLeft` | `Trait` | Sous-objet : trait du bord gauche. |
| `TraitDroite` | `BorderRight` | `Trait` | Sous-objet : trait du bord droite. |

### `styleCadreExtérieur`

Le conteneur qui enveloppe le contenu d'un champ (libellé, zone de saisie, …).
Un cadre n'a pas de texte : il porte le fond, les retraits, le cadre, l'ombre,
le dégradé, l'image de fond, et des surcharges par état.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Couleur de fond (format `Couleur` ; -1 = pas de fond). |
| `RetraitGauche` | `LeftPadding` | `entier` | Marge intérieure gauche en pixels. |
| `RetraitDroit` | `RightPadding` | `entier` | Marge intérieure droite en pixels. |
| `RetraitHaut` | `TopPadding` | `entier` | Marge intérieure haute en pixels. |
| `RetraitBas` | `BottomPadding` | `entier` | Marge intérieure basse en pixels. |
| `Cadre` | `Border` | `Cadre` | Descripteur de cadre imbriqué (voir `Cadre`). |
| `Ombre` | `Shadow` | `styleOmbre` | Ombre portée du champ entier. |
| `Dégradé` | `Gradient` | `styleDegrade` | Dégradé de fond du champ (prime sur `CouleurFond`). |
| `ImageFond` | `BackgroundImage` | `styleImageFond` | Image de fond du champ (peinte au-dessus du fond et du dégradé, sous le contenu). |
| `Etats` | `States` | `styleCadreExterieurEtats` | Surcharges par état du cadre (`survol`, `appuyé`, `focus`, `grisé`). |

### `styleOmbre`

Ombre portée d'un `styleCadreExtérieur`. Une ombre colorée à décalages nuls et
grand flou produit un halo (glow).

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur de l'ombre (format `Couleur` ; 0 = noir). |
| `DécalageX` | `OffsetX` | `entier` | Décalage horizontal de l'ombre en pixels. |
| `DécalageY` | `OffsetY` | `entier` | Décalage vertical de l'ombre en pixels. |
| `Flou` | `Blur` | `entier` | Rayon de flou de l'ombre en pixels (0 = pas d'ombre). |
| `Étendue` | `Spread` | `entier` | Épaississement de l'ombre en pixels. |

### `styleDégradé`

Dégradé de fond d'un `styleCadreExtérieur`. Il ne peint que si `Type` vaut
`dégradéLinéaire` ou `dégradéRadial` ; sinon le fond uni reste.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Type` | `Type` | `entier` | Type de dégradé (`dégradéAucun`, `dégradéLinéaire`, `dégradéRadial`). |
| `Angle` | `Angle` | `entier` | Orientation du dégradé linéaire (0 = horizontal, 90 = vertical ; ignoré en radial). |
| `CouleurDébut` | `StartColor` | `entier` | Couleur du premier arrêt (format `Couleur` ; -1 = non défini). |
| `CouleurFin` | `EndColor` | `entier` | Couleur du dernier arrêt (format `Couleur` ; -1 = non défini). |

### `styleImageFond`

Image de fond d'un `styleCadreExtérieur`. Source absente ou introuvable : rien
n'est peint (repli sur le fond).

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Source` | `Source` | `chaine` | Chemin du fichier image de fond (relatif au dossier courant ; vide = pas d'image). |
| `Cadrage` | `Framing` | `entier` | Mode d'échelle (`cadCentre`, `cadEtire`, `cadHomothetique`, `cadRempli`). |

### `styleZoneSaisie`

La zone éditable d'un champ Saisie ou Combo : texte, fond, retraits, police,
cadre, ombre, dégradé et états visuels.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur du texte (format `Couleur` ; 0 = noir). |
| `CouleurFond` | `BackgroundColor` | `entier` | Couleur de fond (format `Couleur` ; -1 = pas de fond). |
| `RetraitGauche` | `LeftPadding` | `entier` | Marge intérieure gauche en pixels. |
| `RetraitDroit` | `RightPadding` | `entier` | Marge intérieure droite en pixels. |
| `RetraitHaut` | `TopPadding` | `entier` | Marge intérieure haute en pixels. |
| `RetraitBas` | `BottomPadding` | `entier` | Marge intérieure basse en pixels. |
| `Police` | `Font` | `Police` | Descripteur de police imbriqué (voir `Police`). |
| `Cadre` | `Border` | `Cadre` | Descripteur de cadre imbriqué (voir `Cadre`). |
| `Ombre` | `Shadow` | `styleOmbre` | Ombre portée de la zone de saisie. |
| `Dégradé` | `Gradient` | `styleDegrade` | Dégradé de fond de la zone de saisie (prime sur `CouleurFond`). |
| `Etats` | `States` | `styleZoneSaisieEtats` | Surcharges par état (`survol`, `focus`, `grisé`, `lectureSeule`). |

### `styleLibelléSaisie`

Brique de texte statique (sans état) réutilisée par de nombreux styles pour le
libellé intégré, le texte des lignes, des options, etc.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur du texte (format `Couleur` ; 0 = noir). |
| `CouleurFond` | `BackgroundColor` | `entier` | Couleur de fond (format `Couleur` ; -1 = pas de fond). |
| `RetraitGauche` | `LeftPadding` | `entier` | Marge intérieure gauche en pixels. |
| `RetraitDroit` | `RightPadding` | `entier` | Marge intérieure droite en pixels. |
| `RetraitHaut` | `TopPadding` | `entier` | Marge intérieure haute en pixels. |
| `RetraitBas` | `BottomPadding` | `entier` | Marge intérieure basse en pixels. |
| `Police` | `Font` | `Police` | Descripteur de police imbriqué (voir `Police`). |
| `Cadre` | `Border` | `Cadre` | Descripteur de cadre imbriqué (voir `Cadre`). |

### `styleZoneBouton`

La surface interactive du texte d'un bouton : mêmes briques que la zone de
saisie, avec la palette d'états du bouton.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur du texte (format `Couleur` ; 0 = noir). |
| `CouleurFond` | `BackgroundColor` | `entier` | Couleur de fond (format `Couleur` ; -1 = pas de fond). |
| `RetraitGauche` | `LeftPadding` | `entier` | Marge intérieure gauche en pixels. |
| `RetraitDroit` | `RightPadding` | `entier` | Marge intérieure droite en pixels. |
| `RetraitHaut` | `TopPadding` | `entier` | Marge intérieure haute en pixels. |
| `RetraitBas` | `BottomPadding` | `entier` | Marge intérieure basse en pixels. |
| `Police` | `Font` | `Police` | Descripteur de police imbriqué (voir `Police`). |
| `Cadre` | `Border` | `Cadre` | Descripteur de cadre imbriqué (voir `Cadre`). |
| `Etats` | `States` | `styleZoneBoutonEtats` | Surcharges par état (`survol`, `appuyé`, `focus`, `grisé`). |

### `styleImageBouton`

L'icône d'un bouton : sa source et son placement par rapport au texte.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Image` | `Image` | `Image` | Icône du bouton (valeur `Image`, chemin de fichier, ou `Icône` du catalogue). |
| `Position` | `Position` | `entier` | Position de l'icône par rapport au texte (`posBtnImageGauche`, `posBtnImageDroite`, `posBtnImageHaut`, `posBtnImageBas`, `posBtnImageSeule`, `posBtnTexteSeul`). |
| `Etats` | `States` | `styleImageBoutonEtats` | Surcharges d'icône par état : `survol` et `grisé` seulement. |

### `styleCoche`

La marque cochée d'un champ Interrupteur.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur de la marque de coche (format `Couleur` ; -1 = défaut). |

### `stylePuce`

Le rond sélectionné d'un champ Sélecteur (boutons radio).

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur de la puce du bouton radio (format `Couleur` ; -1 = défaut). |

### `styleQuadrillage`

La couleur des séparateurs d'un tableau ou d'une zone répétée.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur des séparateurs du quadrillage (format `Couleur` ; -1 = défaut). |

### `styleVolet`

Une languette d'onglet et son en-tête. Le même type sert au volet actif et aux
volets inactifs.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur du texte de la languette (format `Couleur` ; -1 = défaut du thème). |
| `CouleurFond` | `BackgroundColor` | `entier` | Couleur de fond de la languette (format `Couleur` ; -1 = défaut du thème). |
| `Police` | `Font` | `Police` | Descripteur de police imbriqué (voir `Police`). |
| `Arrondi` | `CornerRadius` | `entier` | Rayon d'arrondi des coins de la languette en pixels (-1 = coins du thème). |
| `Etats` | `States` | `styleVoletEtats` | Surcharge par état de la languette (`survol`). |

### `styleCadreExtérieurOnglet`

Le pane d'un champ Onglet (la zone sous les languettes). Conteneur restreint :
fond et bordure simple seulement.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Couleur de fond du pane (format `Couleur` ; -1 = pas de fond). |
| `Cadre` | `Border` | `CadreOnglet` | Bordure du pane (couleur, épaisseur, arrondi du liseré). |

## 6. Styles de champ par famille

Chaque champ visuel a un type de style dédié, appliqué par
`CHAMP..Style = STY`. Les sous-éléments s'appuient sur les briques de la
section 5.

### `styleSaisie`

Champ Saisie. Appliqué via `SAI_X..Style = STY_Y`.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `ZoneSaisie` | `InputZone` | `styleZoneSaisie` | Zone de saisie (texte éditable). Porte les états via `..Etats[survol/focus/grisé/lectureSeule]`. |
| `Libellé` | `Label` | `styleLibelleSaisie` | Libellé intégré (statique). |
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Conteneur qui enveloppe le libellé et la zone (surcharges par état). |

### `styleLibellé`

Champ Libellé. Appliqué via `LIB_X..Style = STY_Y`.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Libellé` | `Label` | `styleLibelleSaisie` | Texte du libellé (statique). |
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Conteneur qui enveloppe le libellé (surcharges par état). |

### `styleBouton`

Champ Bouton. Appliqué via `BTN_X..Style = STY_Y`.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Libellé` | `Caption` | `styleZoneBouton` | Texte du bouton. Porte les états via `..Etats[survol/appuyé/focus/grisé]`. |
| `Image` | `Image` | `styleImageBouton` | Placement de l'icône du bouton. |
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Conteneur qui enveloppe le bouton (surcharges par état). |

### `styleImage`

Champ Image. La source et le cadrage de l'image sont des propriétés du champ,
pas du style.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Conteneur qui enveloppe l'image (surcharges par état). |

### `styleCodeBarre`

Champ CodeBarres. Le contenu et la symbologie sont des propriétés du champ, pas
du style.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Conteneur qui enveloppe le code-barres (surcharges par état). |

### `styleConteneur`

Champ Conteneur (groupeur passif, sans texte ni état).

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Conteneur qui enveloppe le groupe (statique). |

### `styleInterrupteur`

Champ Interrupteur (cases à cocher).

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Conteneur qui enveloppe les cases (surcharges par état). |
| `TexteOptions` | `OptionText` | `styleLibelleSaisie` | Texte des cases (couleur, police). |
| `Coche` | `CheckMark` | `styleCoche` | Marque de coche. |
| `CadreCoche` | `CheckBox` | `styleCadreExterieur` | Boîte de la coche (fond + cadre). |

### `styleSélecteur`

Champ Sélecteur (boutons radio exclusifs).

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Conteneur qui enveloppe les options (surcharges par état). |
| `TexteOptions` | `OptionText` | `styleLibelleSaisie` | Texte des options (couleur, police). |
| `Puce` | `Bullet` | `stylePuce` | Rond du bouton radio. |
| `CadrePuce` | `BulletBox` | `styleCadreExterieur` | Boîte du rond (fond + cadre). |

### `styleListe`

Champ Liste (list box).

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Cadre et fond de la liste (surcharges par état). |
| `LibelléLignes` | `RowLabel` | `styleLibelleSaisie` | Texte des lignes (couleur, police). |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Texte de la ligne sélectionnée (couleur, police). |

### `styleArbre`

Champ Arbre (vue hiérarchique).

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Cadre et fond de l'arbre (surcharges par état). |
| `LibelléLignes` | `RowLabel` | `styleLibelleSaisie` | Texte des nœuds (couleur, police). |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Texte du nœud sélectionné (couleur, police). |

### `styleCombo`

Champ Combo (liste déroulante). Réunit la structure d'un champ Saisie et le
dropdown d'une liste.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Libellé` | `Label` | `styleLibelleSaisie` | Libellé intégré du combo (couleur, police). |
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Conteneur qui enveloppe le libellé et le champ combo (surcharges par état). |
| `ZoneSaisie` | `InputZone` | `styleZoneSaisie` | Champ combo (zone éditée/affichée). Porte les états via `..Etats[survol/focus/grisé/lectureSeule]`. |
| `LibelléLignes` | `RowLabel` | `styleLibelleSaisie` | Texte des items du popup (couleur, police). |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Texte de l'item sélectionné du popup (couleur, police). |

### `styleTable`

Champ Table (tableau).

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Cadre et fond du tableau (surcharges par état). |
| `TitreColonne` | `ColumnTitle` | `styleLibelleSaisie` | Texte des en-têtes de colonne (couleur, police). |
| `LibelléLignes` | `RowLabel` | `styleLibelleSaisie` | Texte des cellules de ligne (couleur, police). |
| `LignesPaires` | `EvenRows` | `styleLibelleSaisie` | Fond des lignes de rang pair. |
| `LignesImpaires` | `OddRows` | `styleLibelleSaisie` | Fond des lignes de rang impair. |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Texte et fond de la ligne sélectionnée. |
| `LigneSurvolée` | `HoveredRow` | `styleLibelleSaisie` | Texte et fond de la ligne survolée. |
| `Quadrillage` | `Gridlines` | `styleQuadrillage` | Couleur des séparateurs. |

### `styleColonne`

Surcharge locale d'un `styleTable`, colonne par colonne. Toute feuille non
renseignée retombe sur le style du tableau. Appliqué via `COL_X..Style = STY_Y`.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `TitreColonne` | `ColumnTitle` | `styleLibelleSaisie` | Texte de l'en-tête de cette colonne. |
| `LibelléLignes` | `RowLabel` | `styleLibelleSaisie` | Texte des cellules de cette colonne. |
| `LignesPaires` | `EvenRows` | `styleLibelleSaisie` | Fond des lignes paires de cette colonne. |
| `LignesImpaires` | `OddRows` | `styleLibelleSaisie` | Fond des lignes impaires de cette colonne. |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Texte et fond de la ligne sélectionnée sur cette colonne. |
| `LigneSurvolée` | `HoveredRow` | `styleLibelleSaisie` | Texte et fond de la ligne survolée sur cette colonne. |

### `styleJauge`

Champ Jauge (barre de progression).

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Piste, bordure et fond de la jauge (surcharges par état). |
| `Remplissage` | `Fill` | `styleLibelleSaisie` | Barre de progression : la portion remplie (`CouleurFond`). |
| `Libellé` | `Label` | `styleLibelleSaisie` | Texte du pourcentage affiché (couleur, police). |

### `styleZoneRépétée`

Champ Zone répétée (conteneur à répétition). Discret par défaut : fonds
transparents, cadres invisibles.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Cadre et fond du champ entier (surcharges par état). |
| `CadreInterne` | `InnerFrame` | `styleCadreExterieur` | Cadre de chaque répétition. |
| `LignesImpaires` | `OddRows` | `styleLibelleSaisie` | Fond des répétitions de rang impair. |
| `LignesPaires` | `EvenRows` | `styleLibelleSaisie` | Fond des répétitions de rang pair. |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Texte et fond de la répétition sélectionnée. |
| `LigneSurvolée` | `HoveredRow` | `styleLibelleSaisie` | Texte et fond de la répétition survolée. |
| `Séparateur` | `Separator` | `styleQuadrillage` | Couleur du trait de séparation entre répétitions. |

### `styleKanban`

Champ Kanban (colonnes de cartes). Appliqué via `KAN_X..Style = STY_Y`.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Board` | `Board` | `styleKanbanBoard` | Fond du tableau. |
| `Colonne` | `Column` | `styleKanbanColonne` | Colonne et son bandeau d'en-tête. |
| `Carte` | `Card` | `styleKanbanCarte` | Carte (état de base). |
| `CarteSélectionnée` | `SelectedCard` | `styleKanbanCarteEtat` | Carte sélectionnée. |
| `CarteSurvolée` | `HoveredCard` | `styleKanbanCarteEtat` | Carte survolée. |
| `CarteEnDéplacement` | `DraggedCard` | `styleKanbanCarteEnDeplacement` | Carte en glisser-déposer. |

### `styleAgenda`

Champ Agenda (planning jour/semaine). Appliqué via `AGE_X..Style = STY_Y`.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Grille` | `Grid` | `styleAgendaGrille` | Grille horaire (fonds, traits, plage ouvrable). |
| `Entête` | `Header` | `styleAgendaEntete` | En-tête des colonnes-jours. |
| `Carte` | `Card` | `styleAgendaCarte` | Carte de rendez-vous (état de base). |
| `CarteSélectionnée` | `SelectedCard` | `styleAgendaCarteEtat` | Carte sélectionnée. |
| `Aperçu` | `Preview` | `styleAgendaApercu` | Aperçu d'un geste en cours (création, déplacement, redimensionnement). |

### `stylePlanning`

Champ Planning (planning multi-ressources, une colonne par ressource). Appliqué
via `PLN_X..Style = STY_Y`. La plage ouvrable est teintée dès le départ, même sans
borne posée.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Grille` | `Grid` | `stylePlanningGrille` | Grille horaire (fonds, traits, plage ouvrable). |
| `Entête` | `Header` | `stylePlanningEntete` | En-tête des colonnes-jours. |
| `Carte` | `Card` | `stylePlanningCarte` | Carte de rendez-vous (état de base). |
| `CarteSélectionnée` | `SelectedCard` | `stylePlanningCarteEtat` | Carte sélectionnée. |
| `Aperçu` | `Preview` | `stylePlanningApercu` | Aperçu d'un geste en cours (création, déplacement, redimensionnement). |

### `styleCalendrier`

Champ Calendrier. Chaque catégorie de cellule se règle séparément. Coexiste avec
le stylage par jour précis du champ.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Fond` | `Background` | `styleCalendrierFond` | Fond du champ derrière la grille. |
| `Jour` | `Day` | `styleCalendrierCellule` | Jour normal du mois. |
| `WeekEnd` | `Weekend` | `styleCalendrierCellule` | Jours de week-end. |
| `HorsMois` | `OutOfMonth` | `styleCalendrierCellule` | Jours des mois adjacents. |
| `Aujourdhui` | `Today` | `styleCalendrierCellule` | Jour courant. |
| `Sélection` | `Selected` | `styleCalendrierCellule` | Jour sélectionné. |
| `Entête` | `Header` | `styleCalendrierCellule` | En-tête des noms de jours. |
| `NumSemaine` | `WeekNumber` | `styleCalendrierCellule` | Colonne des numéros de semaine. |
| `Navigation` | `Navigation` | `styleCalendrierCellule` | Barre de navigation mois/année. |

### `styleMenuPrincipal`

Menu classique de fenêtre. Toute propriété non posée retombe sur le défaut du
thème.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Barre` | `Bar` | `styleMenuPrincipalBarre` | Bande horizontale du menu (porte l'état `survol`). |
| `SousMenu` | `Submenu` | `styleMenuPrincipalSousMenu` | Panneau déroulant (conteneur, statique). |
| `OptionMenu` | `MenuOption` | `styleMenuPrincipalOption` | Rangée de menu (porte l'état `survol`). |

### `styleMenuContextuel`

Menu contextuel (clic droit) : pas de barre horizontale.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `SousMenu` | `Submenu` | `styleMenuPrincipalSousMenu` | Panneau déroulant (conteneur, statique). |
| `OptionMenu` | `MenuOption` | `styleMenuPrincipalOption` | Rangée de menu (porte l'état `survol`). |

### `styleOnglet`

Champ Onglet. Appliqué via un bloc de style du champ.

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieurOnglet` | Pane : fond et bordure de la zone sous les languettes. |
| `VoletActif` | `ActivePane` | `styleVolet` | Languette sélectionnée (porte l'état `survol`). |
| `VoletInactif` | `InactivePane` | `styleVolet` | Languettes non sélectionnées (porte l'état `survol`). |

## 7. Sous-éléments des champs composites

Les champs agenda, kanban, calendrier et menu décomposent leur apparence en
sous-éléments plats dédiés. Chaque feuille vaut `-1` par défaut (« laisser le
défaut ») ; seules les feuilles posées surchargent le rendu.

### `styleAgendaGrille`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurGouttiere` | `GutterColor` | `entier` | Fond de la gouttière des heures, colonne de gauche (format `Couleur` ; -1 = défaut). |
| `CouleurFond` | `BackgroundColor` | `entier` | Fond des cellules de la grille (format `Couleur` ; -1 = défaut). |
| `CouleurHorsPlage` | `OffHoursColor` | `entier` | Teinte des heures hors de la plage ouvrable (format `Couleur` ; -1 = défaut). |
| `DébutPlage` | `RangeStart` | `entier` | Début de la plage ouvrable en minutes depuis minuit (-1 = défaut). |
| `FinPlage` | `RangeEnd` | `entier` | Fin de la plage ouvrable en minutes depuis minuit (-1 = défaut). |
| `CouleurTraitHeure` | `HourLineColor` | `entier` | Couleur du trait horaire plein (format `Couleur` ; -1 = défaut). |
| `CouleurTraitDemiHeure` | `HalfHourLineColor` | `entier` | Couleur du trait de demi-heure atténué (format `Couleur` ; -1 = défaut). |
| `CouleurTraitColonne` | `ColumnLineColor` | `entier` | Couleur du trait vertical entre colonnes-jours (format `Couleur` ; -1 = défaut). |

### `styleAgendaEntete`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurJour` | `DayColor` | `entier` | Couleur du nom du jour, étage haut (format `Couleur` ; -1 = défaut). |
| `CouleurDate` | `DateColor` | `entier` | Couleur du numéro de date, étage bas (format `Couleur` ; -1 = défaut). |
| `CouleurFondAujourdhui` | `TodayBackgroundColor` | `entier` | Teinte du fond de la colonne du jour courant (format `Couleur` ; -1 = défaut). |
| `CouleurAujourdhui` | `TodayColor` | `entier` | Couleur d'accent du jour courant, date et trait d'heure (format `Couleur` ; -1 = défaut). |
| `Hauteur` | `Height` | `entier` | Hauteur du bandeau d'en-tête en pixels (-1 = défaut). |
| `LargeurGouttière` | `GutterWidth` | `entier` | Largeur de la gouttière des heures en pixels (-1 = défaut). |
| `CouleurHeure` | `HourColor` | `entier` | Couleur des libellés d'heures dans la gouttière (format `Couleur` ; -1 = défaut). |

### `styleAgendaCarte`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Fond par défaut de la carte, sans catégorie (format `Couleur` ; -1 = défaut). |
| `CouleurBordure` | `BorderColor` | `entier` | Couleur du cadre de la carte (format `Couleur` ; -1 = défaut). |
| `Arrondi` | `CornerRadius` | `entier` | Rayon des coins de la carte en pixels (-1 = défaut). |
| `CouleurAccent` | `AccentColor` | `entier` | Couleur d'accent par défaut, bande de gauche sans catégorie (format `Couleur` ; -1 = défaut). |
| `CouleurTitre` | `TitleColor` | `entier` | Couleur du titre du rendez-vous (format `Couleur` ; -1 = défaut). |
| `CouleurHeure` | `HourColor` | `entier` | Couleur de la ligne d'heure sous le titre (format `Couleur` ; -1 = défaut). |
| `PourcentageTeinte` | `TintPercent` | `entier` | Pourcentage de teinte de l'accent vers la surface pour le fond de carte (-1 = défaut). |

### `styleAgendaCarteEtat`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurBordure` | `BorderColor` | `entier` | Couleur du cadre d'accent de la carte sélectionnée (format `Couleur` ; -1 = défaut). |

### `styleAgendaApercu`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Remplissage léger de l'aperçu (format `Couleur` ; -1 = défaut). |
| `CouleurBordure` | `BorderColor` | `entier` | Couleur du cadre plein de l'aperçu (format `Couleur` ; -1 = défaut). |
| `CouleurTexte` | `TextColor` | `entier` | Couleur du texte de l'aperçu, heure et titre du candidat (format `Couleur` ; -1 = défaut). |

### `stylePlanningGrille`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurGouttiere` | `GutterColor` | `entier` | Fond de la gouttière des heures, colonne de gauche (format `Couleur` ; -1 = défaut). |
| `CouleurFond` | `BackgroundColor` | `entier` | Fond des cellules de la grille (format `Couleur` ; -1 = défaut). |
| `CouleurHorsPlage` | `OffHoursColor` | `entier` | Teinte des heures hors de la plage ouvrable (format `Couleur` ; -1 = défaut). |
| `DébutPlage` | `RangeStart` | `entier` | Début de la plage ouvrable en minutes depuis minuit (-1 = défaut). |
| `FinPlage` | `RangeEnd` | `entier` | Fin de la plage ouvrable en minutes depuis minuit (-1 = défaut). |
| `CouleurTraitHeure` | `HourLineColor` | `entier` | Couleur du trait horaire plein (format `Couleur` ; -1 = défaut). |
| `CouleurTraitDemiHeure` | `HalfHourLineColor` | `entier` | Couleur du trait de demi-heure atténué (format `Couleur` ; -1 = défaut). |
| `CouleurTraitColonne` | `ColumnLineColor` | `entier` | Couleur du trait vertical entre colonnes-jours (format `Couleur` ; -1 = défaut). |

### `stylePlanningEntete`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurJour` | `DayColor` | `entier` | Couleur du nom du jour, étage haut (format `Couleur` ; -1 = défaut). |
| `CouleurDate` | `DateColor` | `entier` | Couleur du numéro de date, étage bas (format `Couleur` ; -1 = défaut). |
| `CouleurFondAujourdhui` | `TodayBackgroundColor` | `entier` | Teinte du fond de la colonne du jour courant (format `Couleur` ; -1 = défaut). |
| `CouleurAujourdhui` | `TodayColor` | `entier` | Couleur d'accent du jour courant, date et trait d'heure (format `Couleur` ; -1 = défaut). |
| `Hauteur` | `Height` | `entier` | Hauteur du bandeau d'en-tête en pixels (-1 = défaut). |
| `LargeurGouttière` | `GutterWidth` | `entier` | Largeur de la gouttière des heures en pixels (-1 = défaut). |
| `CouleurHeure` | `HourColor` | `entier` | Couleur des libellés d'heures dans la gouttière (format `Couleur` ; -1 = défaut). |

### `stylePlanningCarte`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Fond par défaut de la carte, sans catégorie (format `Couleur` ; -1 = défaut). |
| `CouleurBordure` | `BorderColor` | `entier` | Couleur du cadre de la carte (format `Couleur` ; -1 = défaut). |
| `Arrondi` | `CornerRadius` | `entier` | Rayon des coins de la carte en pixels (-1 = défaut). |
| `CouleurAccent` | `AccentColor` | `entier` | Couleur d'accent par défaut, bande de gauche sans catégorie (format `Couleur` ; -1 = défaut). |
| `CouleurTitre` | `TitleColor` | `entier` | Couleur du titre du rendez-vous (format `Couleur` ; -1 = défaut). |
| `CouleurHeure` | `HourColor` | `entier` | Couleur de la ligne d'heure sous le titre (format `Couleur` ; -1 = défaut). |
| `PourcentageTeinte` | `TintPercent` | `entier` | Pourcentage de teinte de l'accent vers la surface pour le fond de carte (-1 = défaut). |

### `stylePlanningCarteEtat`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurBordure` | `BorderColor` | `entier` | Couleur du cadre d'accent de la carte sélectionnée (format `Couleur` ; -1 = défaut). |

### `stylePlanningApercu`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Remplissage léger de l'aperçu (format `Couleur` ; -1 = défaut). |
| `CouleurBordure` | `BorderColor` | `entier` | Couleur du cadre plein de l'aperçu (format `Couleur` ; -1 = défaut). |
| `CouleurTexte` | `TextColor` | `entier` | Couleur du texte de l'aperçu, heure et titre du candidat (format `Couleur` ; -1 = défaut). |

### `styleKanbanBoard`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Fond du tableau (format `Couleur` ; -1 = pas de fond). |
| `Marge` | `Margin` | `entier` | Marge intérieure du tableau autour des colonnes en pixels (-1 = défaut). |
| `Espacement` | `Spacing` | `entier` | Espacement horizontal entre colonnes en pixels (-1 = défaut). |

### `styleKanbanColonne`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Fond de la colonne (format `Couleur` ; -1 = pas de fond). |
| `Largeur` | `Width` | `entier` | Largeur plancher d'une colonne en pixels (-1 = défaut). |
| `LargeurMax` | `MaxWidth` | `entier` | Largeur plafond d'une colonne en pixels (-1 = pas de plafond). |
| `CouleurBordure` | `BorderColor` | `entier` | Couleur de la bordure de la colonne (format `Couleur` ; -1 = défaut). |
| `Arrondi` | `CornerRadius` | `entier` | Rayon des coins de la colonne en pixels (-1 = défaut). |
| `Entête` | `Header` | `styleLibelleSaisie` | Bandeau d'en-tête de la colonne (fond du bandeau, couleur du titre). |

### `styleKanbanCarte`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Fond de la carte (format `Couleur` ; -1 = pas de fond). |
| `CouleurBordure` | `BorderColor` | `entier` | Couleur de la bordure de la carte (format `Couleur` ; -1 = défaut). |
| `Arrondi` | `CornerRadius` | `entier` | Rayon des coins de la carte en pixels (-1 = défaut). |
| `Padding` | `Padding` | `entier` | Marge intérieure de la carte en pixels (-1 = défaut). |
| `Titre` | `Title` | `styleLibelleSaisie` | Texte du titre de la carte (couleur). |
| `Texte` | `Text` | `styleLibelleSaisie` | Texte du corps de la carte (couleur). |
| `Pied` | `Footer` | `styleLibelleSaisie` | Texte du pied de la carte (couleur). |

### `styleKanbanCarteEtat`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Fond de la carte sous interaction (format `Couleur` ; -1 = défaut). |
| `CouleurBordure` | `BorderColor` | `entier` | Bordure de la carte sous interaction (format `Couleur` ; -1 = défaut). |

### `styleKanbanCarteEnDeplacement`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Opacité` | `Opacity` | `entier` | Opacité de la carte en cours de déplacement, 0..100 (-1 = défaut). |
| `CouleurLigneInsertion` | `InsertionLineColor` | `entier` | Couleur du trait indiquant la fente de dépôt (format `Couleur` ; -1 = défaut). |

### `styleCalendrierFond`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Fond du champ derrière la grille (format `Couleur` ; -1 = pas de fond). |
| `Marge` | `Margin` | `entier` | Marge intérieure autour de la grille en pixels (-1 = défaut). |

### `styleCalendrierCellule`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Fond de la cellule (format `Couleur` ; -1 = pas de fond). |
| `Couleur` | `Color` | `entier` | Couleur du texte de la cellule (format `Couleur` ; -1 = défaut). |
| `Police` | `Font` | `Police` | Descripteur de police imbriqué (voir `Police`). |

### `styleMenuPrincipalBarre`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur du texte (format `Couleur` ; -1 = défaut du thème). |
| `CouleurFond` | `BackgroundColor` | `entier` | Couleur de fond (format `Couleur` ; -1 = défaut du thème). |
| `Police` | `Font` | `Police` | Descripteur de police imbriqué (voir `Police`). |
| `Etats` | `States` | `styleMenuPrincipalBarreEtats` | Surcharge par état de la barre (`survol`). |

### `styleMenuPrincipalOption`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Couleur du texte (format `Couleur` ; -1 = défaut du thème). |
| `CouleurFond` | `BackgroundColor` | `entier` | Couleur de fond (format `Couleur` ; -1 = défaut du thème). |
| `Police` | `Font` | `Police` | Descripteur de police imbriqué (voir `Police`). |
| `Etats` | `States` | `styleMenuPrincipalOptionEtats` | Surcharge par état de la rangée (`survol` : item survolé, courant, ou parent ouvert). |

### `styleMenuPrincipalSousMenu`

| Field FR | Field EN | Type | Rôle |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Couleur de fond du panneau déroulant (format `Couleur` ; -1 = défaut du thème). |
| `CouleurSéparateur` | `SeparatorColor` | `entier` | Couleur du trait de séparation entre rangées (format `Couleur` ; -1 = défaut du thème). |
| `Arrondi` | `CornerRadius` | `entier` | Rayon d'arrondi des coins du panneau en pixels (0 = coins droits). |
| `Epaisseur` | `Thickness` | `entier` | Épaisseur du liseré du panneau en pixels (0 = liseré invisible). |
| `CouleurBordure` | `BorderColor` | `entier` | Couleur du liseré du panneau (format `Couleur` ; -1 = défaut du thème). |

## 8. Exemples

Un champ Saisie au fond clair, texte gris foncé, bordure fine, qui vire au bleu
au survol :

```owl
STY_Fiche est un styleSaisie
STY_Fiche..CadreExtérieur..CouleurFond = Blanc
STY_Fiche..CadreExtérieur..Cadre..Couleur = GrisClair
STY_Fiche..CadreExtérieur..Cadre..Épaisseur = 1
STY_Fiche..CadreExtérieur..Cadre..Arrondi = 4
STY_Fiche..ZoneSaisie..Couleur = GrisFoncé
STY_Fiche..CadreExtérieur..Etats[survol]..Cadre..Couleur = Bleu

SAI_Nom..Style = STY_Fiche
```

Un tableau avec lignes alternées et en-têtes en gras :

```owl
STY_Liste est un styleTable
STY_Liste..TitreColonne..Police..Gras = Vrai
STY_Liste..LignesPaires..CouleurFond = Blanc
STY_Liste..LignesImpaires..CouleurFond = GrisClair
STY_Liste..LigneSélectionnée..CouleurFond = BleuPastel

TABLE_Clients..Style = STY_Liste
```

Un agenda dont on réduit la plage ouvrable à 8 h – 18 h et où l'on teinte les
cartes :

```owl
STY_AgendaBleu est un styleAgenda
STY_AgendaBleu..Grille..DébutPlage = 480
STY_AgendaBleu..Grille..FinPlage = 1080
STY_AgendaBleu..Carte..CouleurAccent = Bleu
STY_AgendaBleu..Carte..PourcentageTeinte = 12

AGE_Semaine..Style = STY_AgendaBleu
```

Un planning dont on teinte les heures hors plage et le fond du jour courant :

```owl
STY_Planning est un stylePlanning
STY_Planning..Grille..CouleurHorsPlage = GrisClair
STY_Planning..Entête..CouleurFondAujourdhui = BleuPastel
STY_Planning..Carte..CouleurAccent = Bleu
STY_Planning..Carte..PourcentageTeinte = 12

PLN_Semaine..Style = STY_Planning
```

Un style peut aussi se retoucher après son application, directement à travers le
champ :

```owl
SAI_Nom..Style..ZoneSaisie..CouleurFond = JauneClair
```

## Pour aller plus loin

| Sujet | Fiche |
|---|---|
| Couleurs (constantes nommées, format `Couleur`) | `29_couleurs.md` |
| Cycle de vie d'un champ et de ses événements | `15_lifecycle_champs.md` |
| Thèmes et styles nommés | `32_themes.md` |
| Initialisation littérale des types composés | `17_init_litterale.md` |
| Conventions de code | `10_conventions_de_code.md` |
