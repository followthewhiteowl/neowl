# Field styles

The appearance of a visual control is described with a **typed style object**.
Each control family has its own type — `styleInput` for an input zone,
`styleTable` for a grid, `organizerStyle` for an Organizer control,
`schedulerStyle` for a Scheduler control, and so on. The type
exposes, explicitly and checked at compile time, the only properties that
control can render: no free dictionary, no silently ignored invented key.

This chapter covers the common model (declaration, setting, application,
read-back, visual states), the building blocks shared across controls, then the
reference type by type.

## 1. A style is an object

A style is handled like any composite object: a typed variable, nested
sub-objects, property access through the double dot `..`.

```owl
STY_Fiche est un styleSaisie
STY_Fiche..ZoneSaisie..CouleurFond = BleuPastel
STY_Fiche..ZoneSaisie..Police..Gras = Vrai
```

The structure is fixed by the type: `styleSaisie` has exactly three
sub-elements (`ZoneSaisie`, `Libellé`, `CadreExtérieur`). Writing
`STY_Fiche..Bidule = 1` does not compile — the field `Bidule` does not exist on
this type. It is the language's deterministic guarantee applied to styling.

## 2. The four gestures

Working with a style always follows the same sequence.

**Declare** a style variable:

```owl
STY_Fiche est un styleSaisie
```

**Set** the wanted properties, descending into sub-elements with `..`:

```owl
STY_Fiche..CadreExtérieur..CouleurFond = Blanc
STY_Fiche..CadreExtérieur..Cadre..Épaisseur = 1
STY_Fiche..ZoneSaisie..Couleur = GrisFoncé
```

**Apply** the style to the control, by assignment to its `Style` property:

```owl
SAI_Nom..Style = STY_Fiche
```

**Read back** (or adjust afterwards) through the control: the control's `Style`
property is readable and writable sub-element by sub-element.

```owl
SAI_Nom..Style..ZoneSaisie..Couleur = Rouge
coul est un entier = SAI_Nom..Style..ZoneSaisie..Couleur
```

An unset property keeps the type's default (see section 3): it is never
necessary to fill everything in, only what one wants to change.

## 3. Colors, sentinels and units

Color properties are integers in the `Couleur` (`Color`) format (see chapter
`29_couleurs.md`): a named constant (`Rouge`, `BleuPastel`, …), a `Couleur`
literal, or the result of a color function. Lengths (paddings, thicknesses,
radii, offsets, heights) are in **pixels**, font sizes in **typographic
points**, the organizer's time bounds in **minutes since midnight**.

Two "value not set" conventions recur everywhere:

- `CouleurFond = -1` means **no background** (transparent); a text color
  defaults to `0` (black).
- On the recent composite controls (organizer, kanban, calendar, menu, tab),
  **every** leaf defaults to `-1` meaning "keep the theme default": only
  explicitly set leaves override the original appearance.

## 4. Visual states: `..Etats[...]`

Interactive sub-elements carry an `Etats` (`States`) member, indexed by a state
value between brackets. Each state is a flat style that punctually overrides the
base appearance on hover, on focus, and so on.

```owl
STY_Bouton est un styleBouton
STY_Bouton..CadreExtérieur..CouleurFond = BleuPastel
STY_Bouton..CadreExtérieur..Etats[survol]..CouleurFond = Bleu
STY_Bouton..CadreExtérieur..Etats[appuyé]..CouleurFond = BleuFoncé
```

Available states depend on the sub-element: an input zone exposes `survol`
(hover), `focus`, `grisé` (disabled), `lectureSeule` (read-only); a button
exposes `survol`, `appuyé` (pressed), `focus`, `grisé`; a tab pane or a menu
surface exposes only `survol`. A state irrelevant to a sub-element is not
offered by the type. The chain stops at the state: `..Etats[survol]..Etats[...]`
does not exist.

## 5. Shared building blocks

Several sub-objects recur in many styles. Learning them once is enough: they are
set the same way everywhere.

### `Font`

Font descriptor, embedded in every text block (`..Police`).

| Property | EN form | Type | Role |
|---|---|---|---|
| `Nom` | `Name` | `chaîne` | Font family name. Free string (e.g. "Arial") or `iPolice*` constant (`iPoliceLiberationSans`, `iPoliceArial`, …). |
| `Taille` | `Size` | `entier` | Size in typographic points (positive). |
| `Gras` | `Bold` | `booléen` | True = bold weight. |
| `Italique` | `Italic` | `booléen` | True = italic style. |
| `Souligné` | `Underlined` | `booléen` | True = underlined text. |
| `Barré` | `StrikeOut` | `booléen` | True = strikethrough text. |
| `Couleur` | `Color` | `entier` | Text color (`Color` format; 0 = black). |

### `Frame`

Full frame descriptor: color, thickness, radius, choice of edges, plus the
per-corner and per-edge detail.

| Property | EN form | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Frame color (`Color` format; 0 = black). |
| `Epaisseur` | `Thickness` | `entier` | Frame thickness in pixels (0 = invisible frame). |
| `Trait` | `LineStyle` | `entier` | Line style (`TraitContinu`, `TraitTiret`, `TraitPointillé`, …). |
| `Arrondi` | `CornerRadius` | `entier` | Corner radius in pixels (0 = square corners). |
| `Bords` | `Edges` | `entier` | Combination of edges (`BordAucun`, `BordTous` by default, or individual edges). |
| `CoinHautGauche` | `TopLeftCorner` | `Coin` | Sub-object: top-left corner size (`Largeur`, `Hauteur`). |
| `CoinHautDroite` | `TopRightCorner` | `Coin` | Sub-object: top-right corner size. |
| `CoinBasGauche` | `BottomLeftCorner` | `Coin` | Sub-object: bottom-left corner size. |
| `CoinBasDroite` | `BottomRightCorner` | `Coin` | Sub-object: bottom-right corner size. |
| `TraitHaut` | `BorderTop` | `Trait` | Sub-object: top edge line (`Couleur`, `Epaisseur`, `Type`). |
| `TraitBas` | `BorderBottom` | `Trait` | Sub-object: bottom edge line. |
| `TraitGauche` | `BorderLeft` | `Trait` | Sub-object: left edge line. |
| `TraitDroite` | `BorderRight` | `Trait` | Sub-object: right edge line. |

### `styleOuterFrame`

The container wrapping a control's content (label, input zone, …). A frame has
no text: it carries the background, paddings, frame, shadow, gradient,
background image, and per-state overrides.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Background color (`Color` format; -1 = no fill). |
| `RetraitGauche` | `LeftPadding` | `entier` | Left inner padding in pixels. |
| `RetraitDroit` | `RightPadding` | `entier` | Right inner padding in pixels. |
| `RetraitHaut` | `TopPadding` | `entier` | Top inner padding in pixels. |
| `RetraitBas` | `BottomPadding` | `entier` | Bottom inner padding in pixels. |
| `Cadre` | `Border` | `Cadre` | Embedded frame descriptor (see `Frame`). |
| `Ombre` | `Shadow` | `styleOmbre` | Drop shadow of the whole control. |
| `Dégradé` | `Gradient` | `styleDegrade` | Background gradient of the control (overrides `BackgroundColor`). |
| `ImageFond` | `BackgroundImage` | `styleImageFond` | Background image of the control (painted above background and gradient, under the content). |
| `Etats` | `States` | `styleCadreExterieurEtats` | Per-state overrides of the frame (`survol`, `appuyé`, `focus`, `grisé`). |

### `styleShadow`

Drop shadow of a `styleOuterFrame`. A colored shadow with zero offsets and a
large blur produces a glow.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Shadow color (`Color` format; 0 = black). |
| `DécalageX` | `OffsetX` | `entier` | Horizontal shadow offset in pixels. |
| `DécalageY` | `OffsetY` | `entier` | Vertical shadow offset in pixels. |
| `Flou` | `Blur` | `entier` | Shadow blur radius in pixels (0 = no shadow). |
| `Étendue` | `Spread` | `entier` | Shadow spread in pixels. |

### `styleGradient`

Background gradient of a `styleOuterFrame`. It only paints when `Type` is
`dégradéLinéaire` or `dégradéRadial`; otherwise the solid background remains.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Type` | `Type` | `entier` | Gradient type (`dégradéAucun`, `dégradéLinéaire`, `dégradéRadial`). |
| `Angle` | `Angle` | `entier` | Linear gradient orientation (0 = horizontal, 90 = vertical; ignored when radial). |
| `CouleurDébut` | `StartColor` | `entier` | First gradient stop color (`Color` format; -1 = undefined). |
| `CouleurFin` | `EndColor` | `entier` | Last gradient stop color (`Color` format; -1 = undefined). |

### `styleBackgroundImage`

Background image of a `styleOuterFrame`. Missing or unreadable source: nothing
is painted (falls back to the background).

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Source` | `Source` | `chaine` | Background image file path (relative to the current directory; empty = no image). |
| `Cadrage` | `Framing` | `entier` | Scaling mode (`cadCentre`, `cadEtire`, `cadHomothetique`, `cadRempli`). |

### `styleInputZone`

The editable zone of an input or combo control: text, background, paddings,
font, frame, shadow, gradient and visual states.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Text color (`Color` format; 0 = black). |
| `CouleurFond` | `BackgroundColor` | `entier` | Background color (`Color` format; -1 = no fill). |
| `RetraitGauche` | `LeftPadding` | `entier` | Left inner padding in pixels. |
| `RetraitDroit` | `RightPadding` | `entier` | Right inner padding in pixels. |
| `RetraitHaut` | `TopPadding` | `entier` | Top inner padding in pixels. |
| `RetraitBas` | `BottomPadding` | `entier` | Bottom inner padding in pixels. |
| `Police` | `Font` | `Police` | Embedded font descriptor (see `Font`). |
| `Cadre` | `Border` | `Cadre` | Embedded frame descriptor (see `Frame`). |
| `Ombre` | `Shadow` | `styleOmbre` | Drop shadow of the input zone. |
| `Dégradé` | `Gradient` | `styleDegrade` | Background gradient of the input zone (overrides `BackgroundColor`). |
| `Etats` | `States` | `styleZoneSaisieEtats` | Per-state overrides (`survol`, `focus`, `grisé`, `lectureSeule`). |

### `styleInputLabel`

Static text block (no state) reused by many styles for the embedded label, row
text, option text, etc.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Text color (`Color` format; 0 = black). |
| `CouleurFond` | `BackgroundColor` | `entier` | Background color (`Color` format; -1 = no fill). |
| `RetraitGauche` | `LeftPadding` | `entier` | Left inner padding in pixels. |
| `RetraitDroit` | `RightPadding` | `entier` | Right inner padding in pixels. |
| `RetraitHaut` | `TopPadding` | `entier` | Top inner padding in pixels. |
| `RetraitBas` | `BottomPadding` | `entier` | Bottom inner padding in pixels. |
| `Police` | `Font` | `Police` | Embedded font descriptor (see `Font`). |
| `Cadre` | `Border` | `Cadre` | Embedded frame descriptor (see `Frame`). |

### `styleButtonZone`

The interactive surface of a button's text: same blocks as the input zone, with
the button's state palette.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Text color (`Color` format; 0 = black). |
| `CouleurFond` | `BackgroundColor` | `entier` | Background color (`Color` format; -1 = no fill). |
| `RetraitGauche` | `LeftPadding` | `entier` | Left inner padding in pixels. |
| `RetraitDroit` | `RightPadding` | `entier` | Right inner padding in pixels. |
| `RetraitHaut` | `TopPadding` | `entier` | Top inner padding in pixels. |
| `RetraitBas` | `BottomPadding` | `entier` | Bottom inner padding in pixels. |
| `Police` | `Font` | `Police` | Embedded font descriptor (see `Font`). |
| `Cadre` | `Border` | `Cadre` | Embedded frame descriptor (see `Frame`). |
| `Etats` | `States` | `styleZoneBoutonEtats` | Per-state overrides (`survol`, `appuyé`, `focus`, `grisé`). |

### `styleButtonImage`

A button's icon: its source and placement relative to the text.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Image` | `Image` | `Image` | Button icon (`Image` value, file path, or catalog `Icône`). |
| `Position` | `Position` | `entier` | Icon position relative to the text (`posBtnImageGauche`, `posBtnImageDroite`, `posBtnImageHaut`, `posBtnImageBas`, `posBtnImageSeule`, `posBtnTexteSeul`). |
| `Etats` | `States` | `styleImageBoutonEtats` | Per-state icon overrides: `survol` and `grisé` only. |

### `styleCheckMark`

The checked mark of a switch control.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Check mark color (`Color` format; -1 = default). |

### `styleRadioMark`

The selected bullet of a selector control (radio buttons).

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Radio bullet color (`Color` format; -1 = default). |

### `styleGridlines`

The separator color of a table or looper.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Gridline separator color (`Color` format; -1 = default). |

### `stylePane`

A tab pane and its header. The same type serves the active pane and the inactive
panes.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Tab caption text color (`Color` format; -1 = theme default). |
| `CouleurFond` | `BackgroundColor` | `entier` | Tab background color (`Color` format; -1 = theme default). |
| `Police` | `Font` | `Police` | Embedded font descriptor (see `Font`). |
| `Arrondi` | `CornerRadius` | `entier` | Tab corner radius in pixels (-1 = theme corners). |
| `Etats` | `States` | `styleVoletEtats` | Per-state override of the tab (`survol`). |

### `styleTabOuterFrame`

The pane of a tab control (the area below the tabs). Restricted container:
background and simple border only.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Pane background color (`Color` format; -1 = no fill). |
| `Cadre` | `Border` | `CadreOnglet` | Pane border (color, thickness, corner radius). |

## 6. Field styles by family

Every visual control has a dedicated style type, applied with
`CONTROL..Style = STY`. The sub-elements rely on the blocks of section 5.

### `styleInput`

Input control. Applied via `SAI_X..Style = STY_Y`.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `ZoneSaisie` | `InputZone` | `styleZoneSaisie` | Input zone (editable text). Carries states via `..Etats[survol/focus/grisé/lectureSeule]`. |
| `Libellé` | `Label` | `styleLibelleSaisie` | Embedded label (static). |
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Container wrapping the label and the zone (per-state overrides). |

### `styleLabel`

Label control. Applied via `LIB_X..Style = STY_Y`.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Libellé` | `Label` | `styleLibelleSaisie` | Label text (static). |
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Container wrapping the label (per-state overrides). |

### `styleButton`

Button control. Applied via `BTN_X..Style = STY_Y`.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Libellé` | `Caption` | `styleZoneBouton` | Button text. Carries states via `..Etats[survol/appuyé/focus/grisé]`. |
| `Image` | `Image` | `styleImageBouton` | Button icon placement. |
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Container wrapping the button (per-state overrides). |

### `styleImage`

Image control. The image source and framing are control properties, not style
properties.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Container wrapping the image (per-state overrides). |

### `styleBarCode`

Barcode control. The content and symbology are control properties, not style
properties.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Container wrapping the barcode (per-state overrides). |

### `styleContainer`

Container control (passive grouper, no text and no state).

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Container wrapping the group (static). |

### `styleSwitch`

Switch control (checkboxes).

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Container wrapping the checkboxes (per-state overrides). |
| `TexteOptions` | `OptionText` | `styleLibelleSaisie` | Option text (color, font). |
| `Coche` | `CheckMark` | `styleCoche` | Check mark. |
| `CadreCoche` | `CheckBox` | `styleCadreExterieur` | Check box (background + frame). |

### `styleSelector`

Selector control (exclusive radio buttons).

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Container wrapping the options (per-state overrides). |
| `TexteOptions` | `OptionText` | `styleLibelleSaisie` | Option text (color, font). |
| `Puce` | `Bullet` | `stylePuce` | Radio bullet. |
| `CadrePuce` | `BulletBox` | `styleCadreExterieur` | Bullet box (background + frame). |

### `styleList`

List control (list box).

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | List frame and background (per-state overrides). |
| `LibelléLignes` | `RowLabel` | `styleLibelleSaisie` | Row text (color, font). |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Selected row text (color, font). |

### `styleTree`

Tree control (hierarchical view).

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Tree frame and background (per-state overrides). |
| `LibelléLignes` | `RowLabel` | `styleLibelleSaisie` | Node text (color, font). |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Selected node text (color, font). |

### `styleCombobox`

Combo control (drop-down list). Combines the structure of an input control and
a list's dropdown.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Libellé` | `Label` | `styleLibelleSaisie` | Embedded combo label (color, font). |
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Container wrapping the label and the combo field (per-state overrides). |
| `ZoneSaisie` | `InputZone` | `styleZoneSaisie` | Combo field (editable/displayed zone). Carries states via `..Etats[survol/focus/grisé/lectureSeule]`. |
| `LibelléLignes` | `RowLabel` | `styleLibelleSaisie` | Popup item text (color, font). |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Selected popup item text (color, font). |

### `styleTable`

Table control (grid).

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Table frame and background (per-state overrides). |
| `TitreColonne` | `ColumnTitle` | `styleLibelleSaisie` | Column header text (color, font). |
| `LibelléLignes` | `RowLabel` | `styleLibelleSaisie` | Row cell text (color, font). |
| `LignesPaires` | `EvenRows` | `styleLibelleSaisie` | Even-rank row background. |
| `LignesImpaires` | `OddRows` | `styleLibelleSaisie` | Odd-rank row background. |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Selected row text and background. |
| `LigneSurvolée` | `HoveredRow` | `styleLibelleSaisie` | Hovered row text and background. |
| `Quadrillage` | `Gridlines` | `styleQuadrillage` | Separator color. |

### `styleColumn`

Local override of a `styleTable`, column by column. Any unset leaf falls back to
the table's style. Applied via `COL_X..Style = STY_Y`.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `TitreColonne` | `ColumnTitle` | `styleLibelleSaisie` | This column's header text. |
| `LibelléLignes` | `RowLabel` | `styleLibelleSaisie` | This column's cell text. |
| `LignesPaires` | `EvenRows` | `styleLibelleSaisie` | This column's even-row background. |
| `LignesImpaires` | `OddRows` | `styleLibelleSaisie` | This column's odd-row background. |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Selected-row text and background on this column. |
| `LigneSurvolée` | `HoveredRow` | `styleLibelleSaisie` | Hovered-row text and background on this column. |

### `styleGauge`

Gauge control (progress bar).

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Track, border and background of the gauge (per-state overrides). |
| `Remplissage` | `Fill` | `styleLibelleSaisie` | Progress bar: the filled portion (`BackgroundColor`). |
| `Libellé` | `Label` | `styleLibelleSaisie` | Displayed percentage text (color, font). |

### `styleLooper`

Looper control (repeating container). Discreet by default: transparent
backgrounds, invisible frames.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieur` | Whole-control frame and background (per-state overrides). |
| `CadreInterne` | `InnerFrame` | `styleCadreExterieur` | Per-repetition frame. |
| `LignesImpaires` | `OddRows` | `styleLibelleSaisie` | Odd-rank repetition background. |
| `LignesPaires` | `EvenRows` | `styleLibelleSaisie` | Even-rank repetition background. |
| `LigneSélectionnée` | `SelectedRow` | `styleLibelleSaisie` | Selected repetition text and background. |
| `LigneSurvolée` | `HoveredRow` | `styleLibelleSaisie` | Hovered repetition text and background. |
| `Séparateur` | `Separator` | `styleQuadrillage` | Separator line color between repetitions. |

### `styleKanban`

Kanban control (columns of cards). Applied via `KAN_X..Style = STY_Y`.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Board` | `Board` | `styleKanbanBoard` | Board background. |
| `Colonne` | `Column` | `styleKanbanColonne` | Column and its header band. |
| `Carte` | `Card` | `styleKanbanCarte` | Card (base state). |
| `CarteSélectionnée` | `SelectedCard` | `styleKanbanCarteEtat` | Selected card. |
| `CarteSurvolée` | `HoveredCard` | `styleKanbanCarteEtat` | Hovered card. |
| `CarteEnDéplacement` | `DraggedCard` | `styleKanbanCarteEnDeplacement` | Card being dragged. |

### `organizerStyle`

Organizer control (day/week planner). Applied via `AGE_X..Style = STY_Y`.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Grille` | `Grid` | `styleAgendaGrille` | Time grid (backgrounds, lines, working range). |
| `Entête` | `Header` | `styleAgendaEntete` | Day columns header. |
| `Carte` | `Card` | `styleAgendaCarte` | Appointment card (base state). |
| `CarteSélectionnée` | `SelectedCard` | `styleAgendaCarteEtat` | Selected card. |
| `Aperçu` | `Preview` | `styleAgendaApercu` | Preview of a gesture in progress (creation, move, resize). |

### `schedulerStyle`

Scheduler control (multi-resource planner, one column per resource). Applied via
`PLN_X..Style = STY_Y`. The working range is tinted from the start, even with no
bound set.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Grille` | `Grid` | `stylePlanningGrille` | Time grid (backgrounds, lines, working range). |
| `Entête` | `Header` | `stylePlanningEntete` | Day columns header. |
| `Carte` | `Card` | `stylePlanningCarte` | Appointment card (base state). |
| `CarteSélectionnée` | `SelectedCard` | `stylePlanningCarteEtat` | Selected card. |
| `Aperçu` | `Preview` | `stylePlanningApercu` | Preview of a gesture in progress (creation, move, resize). |

### `styleCalendar`

Calendar control. Each cell category is set separately. Coexists with
per-exact-day styling of the control.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Fond` | `Background` | `styleCalendrierFond` | Field background behind the grid. |
| `Jour` | `Day` | `styleCalendrierCellule` | Normal month day. |
| `WeekEnd` | `Weekend` | `styleCalendrierCellule` | Weekend days. |
| `HorsMois` | `OutOfMonth` | `styleCalendrierCellule` | Adjacent-month days. |
| `Aujourdhui` | `Today` | `styleCalendrierCellule` | Current day. |
| `Sélection` | `Selected` | `styleCalendrierCellule` | Selected day. |
| `Entête` | `Header` | `styleCalendrierCellule` | Day-name header. |
| `NumSemaine` | `WeekNumber` | `styleCalendrierCellule` | Week-number column. |
| `Navigation` | `Navigation` | `styleCalendrierCellule` | Month/year navigation bar. |

### `styleMainMenu`

Classic window menu. Any unset property falls back to the theme default.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Barre` | `Bar` | `styleMenuPrincipalBarre` | Horizontal menu strip (carries the `survol` state). |
| `SousMenu` | `Submenu` | `styleMenuPrincipalSousMenu` | Drop-down panel (container, static). |
| `OptionMenu` | `MenuOption` | `styleMenuPrincipalOption` | Menu row (carries the `survol` state). |

### `styleContextMenu`

Context menu (right click): no horizontal bar.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `SousMenu` | `Submenu` | `styleMenuPrincipalSousMenu` | Drop-down panel (container, static). |
| `OptionMenu` | `MenuOption` | `styleMenuPrincipalOption` | Menu row (carries the `survol` state). |

### `styleTab`

Tab control. Applied via the control's style block.

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CadreExtérieur` | `OuterFrame` | `styleCadreExterieurOnglet` | Pane: background and border of the area below the tabs. |
| `VoletActif` | `ActivePane` | `styleVolet` | Selected tab (carries the `survol` state). |
| `VoletInactif` | `InactivePane` | `styleVolet` | Unselected tabs (carries the `survol` state). |

## 7. Sub-elements of composite controls

The organizer, kanban, calendar and menu controls break their appearance into
dedicated flat sub-elements. Each leaf defaults to `-1` ("keep the default");
only set leaves override the rendering.

### `styleOrganizerGrid`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurGouttiere` | `GutterColor` | `entier` | Background of the hours gutter, left column (`Color` format; -1 = default). |
| `CouleurFond` | `BackgroundColor` | `entier` | Background of the grid cells (`Color` format; -1 = default). |
| `CouleurHorsPlage` | `OffHoursColor` | `entier` | Tint of the hours outside the working range (`Color` format; -1 = default). |
| `DébutPlage` | `RangeStart` | `entier` | Working range start in minutes since midnight (-1 = default). |
| `FinPlage` | `RangeEnd` | `entier` | Working range end in minutes since midnight (-1 = default). |
| `CouleurTraitHeure` | `HourLineColor` | `entier` | Color of the solid hour line (`Color` format; -1 = default). |
| `CouleurTraitDemiHeure` | `HalfHourLineColor` | `entier` | Color of the faint half-hour line (`Color` format; -1 = default). |
| `CouleurTraitColonne` | `ColumnLineColor` | `entier` | Color of the vertical line between day columns (`Color` format; -1 = default). |

### `styleOrganizerHeader`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurJour` | `DayColor` | `entier` | Color of the day name, top row (`Color` format; -1 = default). |
| `CouleurDate` | `DateColor` | `entier` | Color of the date number, bottom row (`Color` format; -1 = default). |
| `CouleurFondAujourdhui` | `TodayBackgroundColor` | `entier` | Tint of the current day column background (`Color` format; -1 = default). |
| `CouleurAujourdhui` | `TodayColor` | `entier` | Accent color of the current day, date and current-time line (`Color` format; -1 = default). |
| `Hauteur` | `Height` | `entier` | Header band height in pixels (-1 = default). |
| `LargeurGouttière` | `GutterWidth` | `entier` | Width of the hours gutter in pixels (-1 = default). |
| `CouleurHeure` | `HourColor` | `entier` | Color of the hour labels in the gutter (`Color` format; -1 = default). |

### `styleOrganizerCard`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Default card background, no category (`Color` format; -1 = default). |
| `CouleurBordure` | `BorderColor` | `entier` | Card frame color (`Color` format; -1 = default). |
| `Arrondi` | `CornerRadius` | `entier` | Card corner radius in pixels (-1 = default). |
| `CouleurAccent` | `AccentColor` | `entier` | Default accent color, left strip with no category (`Color` format; -1 = default). |
| `CouleurTitre` | `TitleColor` | `entier` | Appointment title color (`Color` format; -1 = default). |
| `CouleurHeure` | `HourColor` | `entier` | Color of the time line under the title (`Color` format; -1 = default). |
| `PourcentageTeinte` | `TintPercent` | `entier` | Tint percentage from accent toward the surface for the card background (-1 = default). |

### `styleOrganizerCardState`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurBordure` | `BorderColor` | `entier` | Accent frame color of the selected card (`Color` format; -1 = default). |

### `styleOrganizerPreview`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Light fill color of the preview (`Color` format; -1 = default). |
| `CouleurBordure` | `BorderColor` | `entier` | Solid frame color of the preview (`Color` format; -1 = default). |
| `CouleurTexte` | `TextColor` | `entier` | Preview text color, candidate time and title (`Color` format; -1 = default). |

### `styleSchedulerGrid`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurGouttiere` | `GutterColor` | `entier` | Background of the hours gutter, left column (`Color` format; -1 = default). |
| `CouleurFond` | `BackgroundColor` | `entier` | Background of the grid cells (`Color` format; -1 = default). |
| `CouleurHorsPlage` | `OffHoursColor` | `entier` | Tint of the hours outside the working range (`Color` format; -1 = default). |
| `DébutPlage` | `RangeStart` | `entier` | Working range start in minutes since midnight (-1 = default). |
| `FinPlage` | `RangeEnd` | `entier` | Working range end in minutes since midnight (-1 = default). |
| `CouleurTraitHeure` | `HourLineColor` | `entier` | Color of the solid hour line (`Color` format; -1 = default). |
| `CouleurTraitDemiHeure` | `HalfHourLineColor` | `entier` | Color of the faint half-hour line (`Color` format; -1 = default). |
| `CouleurTraitColonne` | `ColumnLineColor` | `entier` | Color of the vertical line between day columns (`Color` format; -1 = default). |

### `styleSchedulerHeader`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurJour` | `DayColor` | `entier` | Color of the day name, top row (`Color` format; -1 = default). |
| `CouleurDate` | `DateColor` | `entier` | Color of the date number, bottom row (`Color` format; -1 = default). |
| `CouleurFondAujourdhui` | `TodayBackgroundColor` | `entier` | Tint of the current day column background (`Color` format; -1 = default). |
| `CouleurAujourdhui` | `TodayColor` | `entier` | Accent color of the current day, date and current-time line (`Color` format; -1 = default). |
| `Hauteur` | `Height` | `entier` | Header band height in pixels (-1 = default). |
| `LargeurGouttière` | `GutterWidth` | `entier` | Width of the hours gutter in pixels (-1 = default). |
| `CouleurHeure` | `HourColor` | `entier` | Color of the hour labels in the gutter (`Color` format; -1 = default). |

### `styleSchedulerCard`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Default card background, no category (`Color` format; -1 = default). |
| `CouleurBordure` | `BorderColor` | `entier` | Card frame color (`Color` format; -1 = default). |
| `Arrondi` | `CornerRadius` | `entier` | Card corner radius in pixels (-1 = default). |
| `CouleurAccent` | `AccentColor` | `entier` | Default accent color, left strip with no category (`Color` format; -1 = default). |
| `CouleurTitre` | `TitleColor` | `entier` | Appointment title color (`Color` format; -1 = default). |
| `CouleurHeure` | `HourColor` | `entier` | Color of the time line under the title (`Color` format; -1 = default). |
| `PourcentageTeinte` | `TintPercent` | `entier` | Tint percentage from accent toward the surface for the card background (-1 = default). |

### `styleSchedulerCardState`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurBordure` | `BorderColor` | `entier` | Accent frame color of the selected card (`Color` format; -1 = default). |

### `styleSchedulerPreview`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Light fill color of the preview (`Color` format; -1 = default). |
| `CouleurBordure` | `BorderColor` | `entier` | Solid frame color of the preview (`Color` format; -1 = default). |
| `CouleurTexte` | `TextColor` | `entier` | Preview text color, candidate time and title (`Color` format; -1 = default). |

### `styleKanbanBoard`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Board background (`Color` format; -1 = no fill). |
| `Marge` | `Margin` | `entier` | Inner board margin around the columns in pixels (-1 = default). |
| `Espacement` | `Spacing` | `entier` | Horizontal spacing between columns in pixels (-1 = default). |

### `styleKanbanColumn`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Column background (`Color` format; -1 = no fill). |
| `Largeur` | `Width` | `entier` | Column floor width in pixels (-1 = default). |
| `LargeurMax` | `MaxWidth` | `entier` | Column cap width in pixels (-1 = no cap). |
| `CouleurBordure` | `BorderColor` | `entier` | Column border color (`Color` format; -1 = default). |
| `Arrondi` | `CornerRadius` | `entier` | Column corner radius in pixels (-1 = default). |
| `Entête` | `Header` | `styleLibelleSaisie` | Column header band (band background, title color). |

### `styleKanbanCard`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Card background (`Color` format; -1 = no fill). |
| `CouleurBordure` | `BorderColor` | `entier` | Card border color (`Color` format; -1 = default). |
| `Arrondi` | `CornerRadius` | `entier` | Card corner radius in pixels (-1 = default). |
| `Padding` | `Padding` | `entier` | Card inner padding in pixels (-1 = default). |
| `Titre` | `Title` | `styleLibelleSaisie` | Card title text (color). |
| `Texte` | `Text` | `styleLibelleSaisie` | Card body text (color). |
| `Pied` | `Footer` | `styleLibelleSaisie` | Card footer text (color). |

### `styleKanbanCardState`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Interaction-state card background (`Color` format; -1 = default). |
| `CouleurBordure` | `BorderColor` | `entier` | Interaction-state card border (`Color` format; -1 = default). |

### `styleKanbanDraggedCard`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Opacité` | `Opacity` | `entier` | Opacity of the dragged card, 0..100 (-1 = default). |
| `CouleurLigneInsertion` | `InsertionLineColor` | `entier` | Color of the line showing the drop slot (`Color` format; -1 = default). |

### `styleCalendarBackground`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Field background behind the grid (`Color` format; -1 = no fill). |
| `Marge` | `Margin` | `entier` | Inner margin around the grid in pixels (-1 = default). |

### `styleCalendarCell`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Cell background (`Color` format; -1 = no fill). |
| `Couleur` | `Color` | `entier` | Cell text color (`Color` format; -1 = default). |
| `Police` | `Font` | `Police` | Embedded font descriptor (see `Font`). |

### `styleMainMenuBar`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Text color (`Color` format; -1 = theme default). |
| `CouleurFond` | `BackgroundColor` | `entier` | Background color (`Color` format; -1 = theme default). |
| `Police` | `Font` | `Police` | Embedded font descriptor (see `Font`). |
| `Etats` | `States` | `styleMenuPrincipalBarreEtats` | Per-state override of the bar (`survol`). |

### `styleMainMenuOption`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `Couleur` | `Color` | `entier` | Text color (`Color` format; -1 = theme default). |
| `CouleurFond` | `BackgroundColor` | `entier` | Background color (`Color` format; -1 = theme default). |
| `Police` | `Font` | `Police` | Embedded font descriptor (see `Font`). |
| `Etats` | `States` | `styleMenuPrincipalOptionEtats` | Per-state override of the row (`survol`: hovered, current, or open-parent row). |

### `styleMainMenuSubmenu`

| Field FR | Field EN | Type | Role |
|---|---|---|---|
| `CouleurFond` | `BackgroundColor` | `entier` | Drop-down panel background color (`Color` format; -1 = theme default). |
| `CouleurSéparateur` | `SeparatorColor` | `entier` | Separator line color between rows (`Color` format; -1 = theme default). |
| `Arrondi` | `CornerRadius` | `entier` | Panel corner radius in pixels (0 = square corners). |
| `Epaisseur` | `Thickness` | `entier` | Panel border thickness in pixels (0 = invisible border). |
| `CouleurBordure` | `BorderColor` | `entier` | Panel border color (`Color` format; -1 = theme default). |

## 8. Examples

An input control with a light background, dark grey text, a thin border that
turns blue on hover:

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

A table with alternating rows and bold headers:

```owl
STY_Liste est un styleTable
STY_Liste..TitreColonne..Police..Gras = Vrai
STY_Liste..LignesPaires..CouleurFond = Blanc
STY_Liste..LignesImpaires..CouleurFond = GrisClair
STY_Liste..LigneSélectionnée..CouleurFond = BleuPastel

TABLE_Clients..Style = STY_Liste
```

An organizer whose working range is narrowed to 8 a.m. – 6 p.m. and whose cards
are tinted:

```owl
STY_AgendaBleu est un styleAgenda
STY_AgendaBleu..Grille..DébutPlage = 480
STY_AgendaBleu..Grille..FinPlage = 1080
STY_AgendaBleu..Carte..CouleurAccent = Bleu
STY_AgendaBleu..Carte..PourcentageTeinte = 12

AGE_Semaine..Style = STY_AgendaBleu
```

A scheduler whose off-hours and current-day background are tinted:

```owl
STY_Planning est un stylePlanning
STY_Planning..Grille..CouleurHorsPlage = GrisClair
STY_Planning..Entête..CouleurFondAujourdhui = BleuPastel
STY_Planning..Carte..CouleurAccent = Bleu
STY_Planning..Carte..PourcentageTeinte = 12

PLN_Semaine..Style = STY_Planning
```

A style can also be adjusted after it has been applied, directly through the
control:

```owl
SAI_Nom..Style..ZoneSaisie..CouleurFond = JauneClair
```

## See also

| Topic | Page |
|---|---|
| Colors (named constants, `Couleur` format) | `29_couleurs.md` |
| Control lifecycle and events | `15_lifecycle_champs.md` |
| Themes and named styles | `32_themes.md` |
| Literal initialization of composite types | `17_init_litterale.md` |
| Coding conventions | `10_conventions_de_code.md` |
