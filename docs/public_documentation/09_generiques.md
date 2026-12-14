# Génériques — classes paramétrées

Un **générique** est une classe écrite une seule fois mais utilisable
avec n'importe quel type, tout en restant **typée et vérifiée à la
compilation**. L'image la plus simple est celle d'un **moule percé
d'un trou** : la classe décrit la mécanique (ranger, restituer,
comparer…) et laisse un emplacement vide, noté `T`, que l'on remplit
au moment de s'en servir (`de cProduit`, `de entier`).

Le bénéfice est direct : une seule définition couvre tous les types,
ce qui évite de recopier une classe par type tout en conservant la
sûreté de type — le compilateur sait, à chaque usage, quel type
concret remplace `T` et refuse les emplois incohérents.

Pré-requis : chapitres `06_poo.md` (classes, méthodes, interfaces) et
`07_poo_avance.md`. Un générique est une classe ordinaire, augmentée
d'un type-paramètre.

---

## 1. Le moule : `une Classe de T`

Une classe générique se déclare en ajoutant `de T` après `est une
Classe`. `T` est un **type-paramètre** : un nom de type fictif,
valable dans toute la classe, qui désignera le type réel choisi à
l'instanciation.

```owl
cDepot est une Classe de T
PUBLIC
    taContenu est un tableau associatif de T

    PROCEDURE Range(clé est une chaîne, valeur est un T)
        :taContenu[clé] = valeur
    FIN

    PROCEDURE Donne(clé est une chaîne) : T
        RENVOYER :taContenu[clé]
    FIN
FIN
```

`T` s'emploie partout où un type est attendu : type d'un membre
(`taContenu est un tableau associatif de T`), type d'un paramètre
(`valeur est un T`), type de retour (`Donne` renvoie un `T`). Le moule
`cDepot` ne sait rien du type concret : il décrit seulement comment
ranger et restituer une valeur de type `T`.

---

## 2. Remplir le moule : instancier

À l'instanciation, `T` est figé sur un type concret par la clause
`de <Type>`. Le même moule donne autant de types distincts que de
types de remplissage.

```owl
cProduit est une Classe
PUBLIC
    sNom est une chaîne

    PROCEDURE Constructeur(nom est une chaîne)
        :sNom = nom
    FIN
FIN
```

```owl
// Un dépôt de produits : T vaut cProduit
dCatalogue est un cDepot de cProduit
dCatalogue.Range("clavier", cProduit("Clavier"))

oLu est un cProduit = dCatalogue.Donne("clavier")
Trace(oLu.sNom)                 // Clavier
```

Le type-paramètre n'est **pas** réservé aux classes métier : il
accepte tout aussi bien un **scalaire**. Le même moule `cDepot`,
réinstancié sur `entier`, range et restitue des entiers.

```owl
// Le MÊME moule cDepot, cette fois sur un scalaire
dScores est un cDepot de entier
dScores.Range("alice", 42)
Trace(dScores.Donne("alice"))   // 42
```

`T` peut même être figé sur un type composé, par exemple
`tableau de entiers` : le moule reste indifférent à ce qu'il
transporte.

---

## 3. Contraindre `T` : débloquer des capacités

Par défaut, le moule ne connaît rien de `T` (voir la règle « boîte
noire », section 4). Pour appeler une méthode précise sur une valeur
de type `T`, il faut **garantir** que tout type de remplissage la
fournira. C'est le rôle d'une **contrainte**, écrite sur une ligne
dédiée, **sujet `T` obligatoire** :

```owl
iComparable est une Interface
    PROCEDURE Rang() : entier
FIN
```

```owl
cTrieur est une Classe de T
    T implemente iComparable
PUBLIC
    PROCEDURE PlusCher(oA est un T, oB est un T) : T
        SI oA.Rang() > oB.Rang() ALORS
            RENVOYER oA
        FIN
        RENVOYER oB
    FIN
FIN
```

La clause `T implemente iComparable` garantit que tout type passé à
`cTrieur` fournit la méthode `Rang`. Le corps du moule peut donc
appeler `oA.Rang()` en toute sûreté. La comparaison se fait **via la
clé exposée par l'interface** (`Rang`), jamais par un opérateur
direct sur `T`.

La contrainte est vérifiée **aux deux bouts** :

- à la **définition**, le moule n'a droit qu'aux méthodes garanties
  par ses contraintes ;
- à l'**instanciation**, le type de remplissage doit honorer chaque
  contrainte, sinon le compilateur refuse :

```owl
// cProduit implémente iComparable : accepté
oTrieur est un cTrieur de cProduit
```

Un type qui n'implémente pas `iComparable` est rejeté à
l'instanciation avec un message explicite :

> `Type entier incompatible avec cTrieur de entier : le paramètre de
> type T est contraint par « T implemente iComparable », que entier
> n'implémente pas.`

Une contrainte peut cumuler plusieurs interfaces
(`T implemente iA, iB`).

---

## 4. La règle « boîte noire »

Sur un `T` **non contraint**, le moule traite la valeur comme une
**boîte noire** : il peut la manipuler **sans regarder dedans**.

**Permis** sur un `T` non contraint :

- l'affecter (`:v_contenu = v`) ;
- la ranger dans une collection (`tableau de T`,
  `tableau associatif de T`) ;
- la passer en argument et la restituer (`RENVOYER`).

**Refusé** sur un `T` non contraint, car rien ne garantit que le type
de remplissage les fournira :

- appeler une méthode (`:v_contenu.Rang()`) ;
- lire un champ (`:v_contenu.nPrix`) ;
- appliquer un opérateur (`oA < oB`).

Chaque tentative interdite produit une erreur de compilation qui
nomme précisément le manque. Appeler une méthode sur un `T` opaque :

> `Méthode 'Rang' introuvable sur T : aucune contrainte ne garantit
> cette méthode (T est opaque sans clause « T implemente »).`

Lire un champ sur un `T` opaque :

> `Champ 'nPrix' introuvable sur T : aucune contrainte ne garantit sa
> structure interne (T est opaque sans clause « T implemente »).`

Même avec une contrainte d'interface, les **opérateurs** restent
indisponibles : une interface garantit des méthodes, pas une relation
d'ordre. Écrire `oA < oB` sous `T implemente iComparable` donne :

> `Opérateur '<' indisponible sur T : la contrainte « T implemente
> iComparable » de cTrieur garantit la méthode Rang(), pas les
> opérateurs. Comparer avec oA.Rang() > oB.Rang().`

La marche à suivre est donc toujours la même : exposer la capacité
voulue sous forme de **méthode d'interface** (ici `Rang`), puis
l'appeler.

---

## 5. Exemple complet : un inventaire

Les pièces se répartissent en un fichier par classe ou interface. Une
interface de comparaison, une classe métier qui l'implémente, un dépôt
générique et un trieur générique contraint.

```owl
// iComparable.owl
iComparable est une Interface
    PROCEDURE Rang() : entier
FIN
```

```owl
// cProduit.owl — comparable par son prix
cProduit est une Classe
    implemente iComparable
PUBLIC
    sNom est une chaîne
    nPrix est un entier

    PROCEDURE Constructeur(nom est une chaîne, prix est un entier)
        :sNom = nom
        :nPrix = prix
    FIN

    PROCEDURE Rang() : entier
        RENVOYER :nPrix
    FIN
FIN
```

```owl
// cDepot.owl — dépôt générique non contraint
cDepot est une Classe de T
PUBLIC
    taContenu est un tableau associatif de T

    PROCEDURE Range(clé est une chaîne, valeur est un T)
        :taContenu[clé] = valeur
    FIN

    PROCEDURE Donne(clé est une chaîne) : T
        RENVOYER :taContenu[clé]
    FIN
FIN
```

```owl
// cTrieur.owl — générique contraint
cTrieur est une Classe de T
    T implemente iComparable
PUBLIC
    PROCEDURE PlusCher(oA est un T, oB est un T) : T
        SI oA.Rang() > oB.Rang() ALORS
            RENVOYER oA
        FIN
        RENVOYER oB
    FIN
FIN
```

Le programme assemble le tout : il range des produits, en relit un,
désigne le plus cher via le trieur contraint, puis réutilise **le même
moule** `cDepot` sur un scalaire.

```owl
dCatalogue est un cDepot de cProduit
dCatalogue.Range("clavier", cProduit("Clavier", 80))
dCatalogue.Range("souris", cProduit("Souris", 30))

oLu est un cProduit = dCatalogue.Donne("clavier")
Trace(oLu.sNom + " : " + oLu.nPrix)         // Clavier : 80

oTrieur est un cTrieur de cProduit
oPlusCher est un cProduit = oTrieur.PlusCher(oLu, dCatalogue.Donne("souris"))
Trace("Le plus cher : " + oPlusCher.sNom)   // Le plus cher : Clavier

dScores est un cDepot de entier
dScores.Range("alice", 42)
Trace(dScores.Donne("alice"))               // 42
```

Sortie :

```text
Clavier : 80
Le plus cher : Clavier
42
```

---

## 6. Limites

Le périmètre actuel des génériques est volontairement resserré :

- **Un seul type-paramètre par classe.** `de T` est accepté ; une
  liste `de A, B` produit une erreur de compilation :
  `Nom de type-paramètre attendu après 'de' (ex. : Classe de T).`
- **Pas d'opérateur direct sur `T`.** Une contrainte d'interface
  débloque des **méthodes**, pas les opérateurs. Comparer passe par
  une clé exposée (`oA.Rang() > oB.Rang()`).
- **Contrainte par interface.** La capacité se garantit via
  `T implemente iXxx`. La conformité est toujours **explicite** : un
  type doit déclarer `implemente iXxx` pour entrer dans un générique
  contraint sur `iXxx`.
- **Pas de référence au type lui-même dans la contrainte.** On
  contraint `T` à fournir des méthodes nommées, on ne le relie pas à
  sa propre famille par un paramètre récursif.

---

## Aliases anglais

| FR canon | EN canon |
|---|---|
| `est une Classe de T` | `is a Class of T` |
| `T implemente iXxx` | `T implements iXxx` |
| `tableau associatif de T` | `associative array of T` |
| `Interface` | `Interface` |
| `RENVOYER` | `RETURN` |
| `SI / ALORS / FIN` | `IF / THEN / END` |
| `entier` | `integer` |
| `chaîne` | `string` |

---

## Pour aller plus loin

| Sujet | Fiche |
|---|---|
| Bases de la POO (classes, interfaces) | `06_poo.md` |
| POO — concepts avancés | `07_poo_avance.md` |
| Système de types et coercions | `01_types_et_coercions.md` |
| Préfixes de nommage (`c`, `i`, `s`, `n`…) | `12_prefixes_de_nommage.md` |
