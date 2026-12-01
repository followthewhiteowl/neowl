# HTML authoring — writing HTML on the server

The **`HtmlNode`** type (`HtmlNœud`) is the workshop for writing server-rendered
HTML. It complements the service layer (`RESTService`, see `40_services_rest.md`):
where `RESTService` answers requests, `HtmlNode` builds the HTML returned —
**escaped by default** (XSS protection) and **well-formed by construction**.

An `HtmlNode` replaces string concatenation, which escapes nothing and guarantees
no structure.

## The `HtmlNode` type

An HTML tree node has three fields:

```owl
myNode is a HtmlNode = {
	Tag        = p
	Attributes = {"class": "intro"}
	Children   = ["Hello world"]
}
```

- **`Tag`** — the tag name. A value of the `htmlTag` enumeration (the 113 HTML5
  tags: `div`, `span`, `ul`, `li`, `a`, `img`, `button`…) **or** a free-form string
  for a custom web component (`Tag = "my-widget"`).
- **`Attributes`** — a key → value table of attributes. Keys are written verbatim
  between quotes (`{"class": "x", "href": "/y", "hx-post": "/z", "data-id": "7"}`).
- **`Children`** — the node content.

## A child: a node or text

A child is of **two natures**: either another `HtmlNode` (an element) or a
**string** (text, **escaped**). An array is simply a list of those two, flattened —
handy for the result of a loop. The model is recursive: an HTML tree is nodes whose
children are nodes or text, all the way down.

```owl
// <p>Hello <b>Alice</b>, welcome.</p>
greeting is a HtmlNode = {
	Tag      = p
	Children = [ "Hello ", { Tag = b, Children = ["Alice"] }, ", welcome." ]
}
```

Text and elements freely interleave in `Children`.

A longer `Children` array spans several lines by ending each line with `...` after the
comma — the first element stays on the `[` line (a lone `[` at end of line opens a
multi-line string, not an array):

```owl
menu is a HtmlNode = {Tag = ul, Children = [{Tag = li, Children = ["Home"]}, ...
		{Tag = li, Children = ["Profile"]}, ...
		{Tag = li, Children = ["Sign out"]}]}
```

## Escaping by default

Every string child is **escaped** on output: `<`, `>`, `&` become `&lt;`, `&gt;`,
`&amp;`; attribute values also escape `"`. Data coming from a request therefore
cannot inject a tag — the XSS hole is closed by construction.

```owl
// Children = ["<script>alert(1)</script>"]  →  rendered: &lt;script&gt;alert(1)&lt;/script&gt;
```

## Rendering the tree

`HtmlNodeToString(node)` (`HtmlNœudVersChaîne`) turns the tree into an HTML string.
In a `RESTService` handler, assigning an `HtmlNode` to the response body **renders
it automatically**, with a default `Content-Type: text/html`:

```owl
PROCEDURE onRequest()
	Myself..Response..Body = { Tag = h1, Children = ["Oracle IT"] }
	// served body: <h1>Oracle IT</h1>, Content-Type text/html
END
```

## Components and iteration

A **component** is a procedure that returns an `HtmlNode` (or an `array of HtmlNode`
for a multi-root fragment). Iteration uses `Map`:

```owl
PROCEDURE clientRow(c is a Client) : HtmlNode
	RETURN { Tag = li, Children = [c.Name] }
END

PROCEDURE clientList(clients is an array of Client) : HtmlNode
	RETURN { Tag = ul, Attributes = {"class": "clients"},
	         Children = Map(clients, clientRow) }
END
```

A fragment with no wrapping tag (several root elements to insert, common with a
partial render) is expressed as a plain `array of HtmlNode`.

To assemble a tree step by step, `Add` appends a child and chains — handy when
children come from several sources:

```owl
container is a HtmlNode = { Tag = ul, Children = [] }
container..Children.Add(firstItem).Add(secondItem)
```

## Guarantees and rendering rules

- **Void tags** — the 13 contentless tags (`img`, `input`, `br`, `hr`, `meta`,
  `link`, `base`, `area`, `col`, `embed`, `source`, `track`, `wbr`) **refuse
  children at compile time**: `{ Tag = img, Children = ["x"] }` is an error, not a
  silent drop.
- **Boolean attributes** — a boolean value renders the attribute bare when true,
  omits it when false: `{ Tag = input, Attributes = {"type": "checkbox",
  "checked": True} }` → `<input type="checkbox" checked>`.
- **`<script>` and `<style>`** — their content is JavaScript/CSS, not HTML: it is
  **not** escaped.
- **Full document** — an `html` root node automatically emits the `<!DOCTYPE html>`
  prefix. A fragment (root ≠ `html`) emits none.

## HTMX attributes

The `hx-*` and `data-*` attributes are plain entries of the `Attributes` table — no
dedicated surface:

```owl
// <button hx-post="/counter/incr" hx-target="#value">+1</button>
button is a HtmlNode = {
	Tag        = button
	Attributes = {"hx-post": "/counter/incr", "hx-target": "#value"}
	Children   = ["+1"]
}
```

## Boundary

The workshop produces the **HTML structure** and attributes. CSS is written
separately and served as static files; HTMX is a client library, also served
statically. The workshop neither compiles nor bundles assets.

---

## Further reading

| Topic | Chapter |
|---|---|
| REST services, routes, HTMX | `40_services_rest.md` |
| Key → value tables | `30_tableaux_associatifs.md` |
| Literal initialization `{ ... }` | `17_init_litterale.md` |
