# Generics — parameterized classes

A **generic** is a class written once but usable with any type, while
remaining **typed and checked at compilation**. The simplest picture
is a **mould with a hole** in it: the class describes the mechanics
(store, return, compare…) and leaves one empty slot, written `T`,
filled when the class is actually used (`of cProduct`, `of integer`).

The benefit is direct: a single definition covers every type, which
avoids copying one class per type while keeping type safety — the
compiler knows, at each use site, which concrete type replaces `T`,
and rejects inconsistent uses.

Prerequisites: pages `06_poo.md` (classes, methods, interfaces) and
`07_poo_avance.md`. A generic is an ordinary class, augmented with a
type parameter.

---

## 1. The mould: `a Class of T`

A generic class is declared by adding `of T` after `is a Class`. `T`
is a **type parameter**: a stand-in type name, valid throughout the
class, that will denote the real type chosen at instantiation.

```owl
cStore is a Class of T
PUBLIC
    taContent is an associative array of T

    PROCEDURE Put(key is a string, value is a T)
        :taContent[key] = value
    END

    PROCEDURE Get(key is a string) : T
        RETURN :taContent[key]
    END
END
```

`T` is used wherever a type is expected: member type
(`taContent is an associative array of T`), parameter type
(`value is a T`), return type (`Get` returns a `T`). The `cStore` mould
knows nothing about the concrete type: it only describes how to store
and return a value of type `T`.

---

## 2. Filling the mould: instantiation

At instantiation, `T` is frozen to a concrete type by the `of <Type>`
clause. The same mould yields as many distinct types as filling types.

```owl
cProduct is a Class
PUBLIC
    sName is a string

    PROCEDURE Constructor(name is a string)
        :sName = name
    END
END
```

```owl
// A store of products: T is cProduct
dCatalog is a cStore of cProduct
dCatalog.Put("keyboard", cProduct("Keyboard"))

oRead is a cProduct = dCatalog.Get("keyboard")
Trace(oRead.sName)              // Keyboard
```

The type parameter is **not** reserved to business classes: it accepts
a **scalar** just as well. The same `cStore` mould, reinstantiated on
`integer`, stores and returns integers.

```owl
// The SAME cStore mould, this time on a scalar
dScores is a cStore of integer
dScores.Put("alice", 42)
Trace(dScores.Get("alice"))     // 42
```

`T` can even be frozen on a composite type, such as
`array of integers`: the mould stays indifferent to what it carries.

---

## 3. Constraining `T`: unlocking capabilities

By default, the mould knows nothing about `T` (see the "black box"
rule, section 4). To call a specific method on a value of type `T`,
one must **guarantee** that every filling type provides it. That is
the role of a **constraint**, written on a dedicated line, with the
subject `T` **mandatory**:

```owl
iComparable is an Interface
    PROCEDURE Rank() : integer
END
```

```owl
cSorter is a Class of T
    T implements iComparable
PUBLIC
    PROCEDURE Pricier(oA is a T, oB is a T) : T
        IF oA.Rank() > oB.Rank() THEN
            RETURN oA
        END
        RETURN oB
    END
END
```

The clause `T implements iComparable` guarantees that any type passed
to `cSorter` provides the `Rank` method. The body of the mould can
therefore call `oA.Rank()` safely. Comparison goes **through the key
exposed by the interface** (`Rank`), never through a direct operator
on `T`.

The constraint is checked **at both ends**:

- at the **definition**, the mould may only use the methods its
  constraints guarantee;
- at the **instantiation**, the filling type must honor each
  constraint, otherwise the compiler rejects it:

```owl
// cProduct implements iComparable: accepted
oSorter is a cSorter of cProduct
```

A type that does not implement `iComparable` is rejected at
instantiation with an explicit message:

> `Type integer is incompatible with cSorter of integer: the type
> parameter T is constrained by « T implements iComparable », which
> integer does not implement.`

A constraint may combine several interfaces (`T implements iA, iB`).

---

## 4. The "black box" rule

On an **unconstrained** `T`, the mould treats the value as a **black
box**: it may handle it **without looking inside**.

**Allowed** on an unconstrained `T`:

- assigning it (`:v_content = v`);
- storing it in a collection (`array of T`, `associative array of T`);
- passing it as an argument and returning it (`RETURN`).

**Rejected** on an unconstrained `T`, because nothing guarantees the
filling type will provide them:

- calling a method (`:v_content.Rank()`);
- reading a field (`:v_content.nPrice`);
- applying an operator (`oA < oB`).

Each forbidden attempt produces a compilation error naming the exact
gap. Calling a method on an opaque `T`:

> `Method 'Rank' not found on T: no constraint guarantees this method
> (T is opaque without a « T implements » clause).`

Reading a field on an opaque `T`:

> `Field 'nPrice' not found on T: no constraint guarantees its
> internal structure (T is opaque without a « T implements » clause).`

Even with an interface constraint, **operators** remain unavailable:
an interface guarantees methods, not an ordering relation. Writing
`oA < oB` under `T implements iComparable` gives:

> `Operator '<' unavailable on T: the constraint « T implements
> iComparable » of cSorter guarantees the method Rank(), not
> operators. Compare with oA.Rank() > oB.Rank().`

The approach is therefore always the same: expose the wanted
capability as an **interface method** (here `Rank`), then call it.

---

## 5. A complete example: an inventory

The pieces split into one file per class or interface. A comparison
interface, a business class that implements it, a generic store and a
constrained generic sorter.

```owl
// iComparable.owl
iComparable is an Interface
    PROCEDURE Rank() : integer
END
```

```owl
// cProduct.owl — comparable by its price
cProduct is a Class
    implements iComparable
PUBLIC
    sName is a string
    nPrice is an integer

    PROCEDURE Constructor(name is a string, price is an integer)
        :sName = name
        :nPrice = price
    END

    PROCEDURE Rank() : integer
        RETURN :nPrice
    END
END
```

```owl
// cStore.owl — unconstrained generic store
cStore is a Class of T
PUBLIC
    taContent is an associative array of T

    PROCEDURE Put(key is a string, value is a T)
        :taContent[key] = value
    END

    PROCEDURE Get(key is a string) : T
        RETURN :taContent[key]
    END
END
```

```owl
// cSorter.owl — constrained generic
cSorter is a Class of T
    T implements iComparable
PUBLIC
    PROCEDURE Pricier(oA is a T, oB is a T) : T
        IF oA.Rank() > oB.Rank() THEN
            RETURN oA
        END
        RETURN oB
    END
END
```

The program ties it together: it stores products, reads one back,
picks the pricier one through the constrained sorter, then reuses
**the same mould** `cStore` on a scalar.

```owl
dCatalog is a cStore of cProduct
dCatalog.Put("keyboard", cProduct("Keyboard", 80))
dCatalog.Put("mouse", cProduct("Mouse", 30))

oRead is a cProduct = dCatalog.Get("keyboard")
Trace(oRead.sName + " : " + oRead.nPrice)      // Keyboard : 80

oSorter is a cSorter of cProduct
oPricier is a cProduct = oSorter.Pricier(oRead, dCatalog.Get("mouse"))
Trace("Pricier: " + oPricier.sName)            // Pricier: Keyboard

dScores is a cStore of integer
dScores.Put("alice", 42)
Trace(dScores.Get("alice"))                    // 42
```

Output:

```text
Keyboard : 80
Pricier: Keyboard
42
```

---

## 6. Limits

The current scope of generics is deliberately narrow:

- **A single type parameter per class.** `of T` is accepted; a list
  `of A, B` produces a compilation error:
  `Expected type-parameter name after 'of' (e.g.: Class of T).`
- **No direct operator on `T`.** An interface constraint unlocks
  **methods**, not operators. Comparison goes through an exposed key
  (`oA.Rank() > oB.Rank()`).
- **Constraint by interface.** The capability is guaranteed via
  `T implements iXxx`. Conformance is always **explicit**: a type must
  declare `implements iXxx` to enter a generic constrained on `iXxx`.
- **No reference to the type itself in the constraint.** `T` is
  constrained to provide named methods; it is not tied to its own
  family through a recursive parameter.

---

## English aliases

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

## See also

| Topic | Page |
|---|---|
| OOP basics (classes, interfaces) | `06_poo.md` |
| OOP — advanced concepts | `07_poo_avance.md` |
| Type system and coercions | `01_types_et_coercions.md` |
| Naming prefixes (`c`, `i`, `s`, `n`…) | `12_prefixes_de_nommage.md` |
