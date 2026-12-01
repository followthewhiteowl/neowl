# Building for the web with OWL

*A proven approach to server-side rendering — not the only one.*

This chapter places OWL in the web development landscape, then describes one
concrete way to build an application: render the HTML on the server, send it
complete to the browser, and afterwards exchange only what changes. This
approach is **one proposal among others**, presented end to end so that it can
be reproduced — including without tooling assistance. Each topic points to the
chapter that details it, rather than being re-explained here.

## 1. The web families

Producing a viewable web page means answering one question: **who builds the
HTML the browser sees, and when?** Three broad families answer differently.

**Server-side rendering (SSR).** The server assembles the complete page and
sends it ready to display. The browser receives HTML it only has to paint. On
each significant interaction, it asks the server again for a page — or a page
fragment — already rendered. This is the historical model of the web, modernised
by families such as Hotwire (Rails), LiveView (Phoenix) or `templ` (Go).

**Client-side rendering.** The server sends a near-empty page and a bundle of
JavaScript. That code, running in the browser, builds the interface, updates it,
and talks to the server in the background to fetch raw data. Its most common form
is the **single-page application** (SPA), built with React, Vue or Angular.

**Hybrid.** Various approaches mix the two: a first page rendered by the server
for immediate display, then a takeover by client-side JavaScript that
"rehydrates" the interface. Full application frameworks (Next.js, Nuxt,
SvelteKit) explore this ground.

Four axes separate these families:

| Axis | Server-side rendering | Client-side rendering |
|---|---|---|
| **Build / transpilation step** | Often absent: the server produces the HTML directly. | Required: the source code is transpiled and bundled before being served. |
| **Virtual DOM** | None: the browser paints the HTML it receives. | Central: an in-memory copy of the tree computes updates. |
| **Client state to reconcile** | Minimal: the reference state lives on the server. | Significant: the state lives in the browser and must stay consistent with the server. |
| **Real time / collaborative** | Through streams pushed from the server, added as needed. | Natural once the client state is in place, at the cost of managing it. |

No family is "better" in the absolute: the choice follows the application's
**needs and priorities**. A need for **offline** operation or **rich real-time
collaboration** leans toward client rendering, which keeps the state in the
browser. A site centred on **content, forms, back-office screens** leans toward
server rendering: fast first paint, linear code, little browser-side machinery —
at the cost of a network round-trip for each major change. Client rendering, in
turn, pays for its interactivity with a build chain, a state to synchronise and
more code to maintain; the hybrid aims for both at the price of complexity. So
the choice follows, first, what the application requires most.

## 2. Where OWL stands

OWL does not lock itself into any family: it **proposes and supports**, for now,
the **server-side rendering** approach. The server builds the page from typed,
readable code, sends it complete, then exchanges small fragments as interactions
happen. This is **one proven way of doing things**, offered turnkey — not a
single truth, and nothing prevents pairing OWL with a client-rendered front
served as static files. Other approaches may be supported later; this one is the
first.

## 3. Sharing responsibilities

Rendering on the server does not mean doing everything on the server. Three roles
share the work, from the most central to the most local.

- **The server renders the HTML.** This is the main role: an `HTTPOperation`
  answers a request by building an `HtmlNode` tree, escaped by default. See
  [The HTML workshop](45_atelier_html.en.md) (`owl learn html`).
- **A JavaScript library handles the fragment exchange.** A small browser-side
  script (served as a plain `.js` file) intercepts a click or a form submission,
  asks the server for a **fragment of HTML**, then replaces the targeted portion
  of the page — without reloading the whole page. The common representative is
  [htmx](https://htmx.org).
- **Another JavaScript library handles purely local interactivity.** Opening a
  menu, toggling a class, showing a panel: these gestures do not need the server.
  A small declarative script (also a plain `.js` file) handles them directly in
  the page. The common representative is [Alpine](https://alpinejs.dev).

**htmx and Alpine are interchangeable.** They are cited as representatives of a
kind, not imposed: they are ordinary client libraries, served statically, that
any equivalent can replace without changing how OWL renders the HTML. OWL
depends on neither.

### Decision guide

For a given interaction, three questions in order:

| The question | The answer |
|---|---|
| Does the interaction need data or logic that live on the server (database, session, computation)? | **The server.** An `HTTPOperation` renders the up-to-date page or fragment. |
| Do you need to refresh a portion of the page without reloading everything, from content the server can produce? | **A fragment.** An htmx-style library asks the server and replaces the targeted area. |
| Is the interaction purely visual and local, asking nothing of the server? | **Local JavaScript.** An Alpine-style library handles it in the page. |

The rule fits in one sentence: **as long as reference data is at stake, the
server decides**; the client handles only immediate visual comfort.

## 4. The dev loop

The daily gesture is a single command:

```
owl dev home.owl
```

No parameter is mandatory: by default the service listens on **`127.0.0.1:8080`**
(override with `--port N` and `--bind address`). The command serves the service
**and** watches the files: on every save of an `.owl` file (or an asset in the
`static/` directory, introduced in § 5), the code is recompiled if needed and the
browser refreshes on its own. Edit, look, repeat — with no manual restart. If a
compilation fails, the running server keeps serving the last valid version while
you fix it.

For non-interactive use — a demo, a deployment — `owl serve` serves the same
application **without** the automatic reload:

```
owl serve home.owl
```

Details of the listening options (`--port`, `--bind`):
[REST services](40_services_rest.en.md) (`owl learn rest`), section
"Starting the server".

## 5. A minimal end-to-end example

The goal of this section: a complete project, reproducible as-is. A service that
counts a visitor's visits and shows a page stating it, with the client libraries
served alongside.

### Project layout

```
my_site/
├── projet.owl          # marks the project boundary (minimal "is a Project" block)
├── home.owl            # the ServiceREST and its operations
└── static/             # files served as-is (mounted by StaticFiles)
    ├── htmx.min.js     # https://htmx.org   (fragment library)
    ├── alpine.min.js   # https://alpinejs.dev (local interactivity)
    └── style.css       # the site style sheet
```

The `projet.owl` file marks the **project boundary** and enables the scan of
subdirectories. It declares a minimal `is a Project` block — at least the
language:

```owl
MySite is a Project
	PROPERTIES
		Languages = ["en"]
	END
END
```

The client libraries and the style sheet are plain files dropped into `static/`:
no installation, no bundling. Downloading them once from the addresses shown in
the comments is enough.

### The service

```owl
HomeService is a ServiceREST

	stSession is a Structure
		nVisits is an integer
	END

	PROPERTIES
		BaseUrl          = ["app"]
		SessionStructure = stSession
		// Mounts the static/ directory under /app/static/ :
		//   htmx.min.js  -> https://htmx.org
		//   alpine.min.js -> https://alpinejs.dev
		StaticFiles      = {UrlPrefix: ["static"], SourceDirectory: "static"}
	END

	Page is an HTTPOperation
		PROPERTIES
			Method     = httpGet
			Path       = ["home"]
			Responses  = [httpOk]
			StatusCode = httpOk
		END
		PROCEDURE onRequest()
			Myself..Session.nVisits = Myself..Session.nVisits + 1

			// The <head> loads the style sheet and the two client libraries.
			style  is an HtmlNode = {Tag = link,   Attributes = {"rel": "stylesheet", "href": "/app/static/style.css"}}
			htmx   is an HtmlNode = {Tag = script, Attributes = {"src": "/app/static/htmx.min.js"}}
			alpine is an HtmlNode = {Tag = script, Attributes = {"src": "/app/static/alpine.min.js", "defer": True}}
			head   is an HtmlNode = {Tag = head, Children = [style, htmx, alpine]}

			// The <body> shows the session's visit counter.
			title   is an HtmlNode = {Tag = h1, Children = ["Welcome"]}
			counter is an HtmlNode = {Tag = p,  Children = ["Visit number " + Myself..Session.nVisits]}
			body    is an HtmlNode = {Tag = body, Children = [title, counter]}

			// Assemble the page, then set it as the response body.
			page is an HtmlNode = {Tag = html, Children = [head, body]}
			Myself..Response..Body = page
		END
	END
END
```

### The static file mapping

`StaticFiles` links a **URL prefix** to a **disk directory**: here
`UrlPrefix: ["static"]` placed under `BaseUrl = ["app"]` exposes the `static/`
directory at the URL `/app/static/`. A request to `/app/static/style.css`
returns the content of the file `static/style.css`; `/app/static/htmx.min.js`
returns `static/htmx.min.js`. That is why the `<link>` and `<script>` tags on the
page point to `/app/static/...`: the URL path mirrors the disk path under the
mounted prefix.

Assigning an `HtmlNode` to `Myself..Response..Body` renders it as `text/html`.
`Myself..Session` denotes the current visitor's session; its `nVisits` field is
checked at compile time. Launch it all with automatic reloading:

```
owl dev home.owl
```

The details of the mount (`Content-Type` deduction, subdirectories, security)
are in [REST services](40_services_rest.en.md) (`owl learn rest`), section
"Serving static files".

## 6. Deploying

**The model to keep in mind.** An OWL web application is not a set of files
dropped into a web server's root (the model of a static site or of PHP). It is a
**standalone HTTP server**: the executable is a **long-running process that
listens on a port**, renders the HTML itself and serves its own assets. You don't
"host" it *inside* IIS or Apache — you put them **in front**, as a reverse proxy.
This is the deployment of a self-hosted application server, like a Node, Go or
ASP.NET Core app.

Moving from the dev loop to a live deployment is then done brick by brick, each
detailed in its own chapter:

- **Package the server binary.** `owl-build` recognises a project that declares
  a `ServiceREST` and produces a **standalone server executable**: a single file
  to deploy, with no interpreter or host dependency. See
  [Packaging an application](43_packaging.en.md) (`owl learn packaging`),
  section "Packaging a server (ServiceREST)".
- **Open to the network.** By default the server listens only on `127.0.0.1`.
  Exposing it externally is done at launch, with `--bind 0.0.0.0` and `--port N`.
  See [REST services](40_services_rest.en.md) (`owl learn rest`), section
  "Starting the server".
- **Place behind a reverse proxy with TLS termination.** The OWL server listens
  locally (e.g. `127.0.0.1:8080`); an intermediary receives the public traffic,
  handles HTTPS and forwards the request to the executable's port — **IIS**
  (*Application Request Routing* module), **Apache** (`mod_proxy`: `ProxyPass`),
  **nginx** (`proxy_pass`), HAProxy… The `X-Forwarded-For` / `X-Forwarded-Proto`
  headers set by the gateway are read from `Myself..Request..Headers`. See
  [REST services](40_services_rest.en.md) (`owl learn rest`), section
  "Responding" (reading the incoming request headers).
- **Provide secrets through the environment.** Session signing key, API key,
  credentials: never in the source code, always read from the process
  environment. See
  [Environment variables](46_variables_environnement.en.md) (`owl learn env`),
  and [Sessions](47_sessions.en.md) (`owl learn sessions`) for the session key
  (`KeyEnv`).
- **Supervise the process.** The executable stays listening until it is stopped:
  handing it to a system service manager (systemd service, Windows service…)
  ensures its restart and logging.

### A concrete example

In practice, three gestures: produce the executable, run it as a service, place
it behind a reverse proxy.

1. **Produce** the server binary: `owl-build my_site`.
2. **Run** it listening locally, under a service manager that restarts it:
   `my_site --port 8080`.
3. **Expose** it over HTTPS through the reverse proxy.

With nginx, for example:

```
server {
    listen 443 ssl;
    server_name example.com;
    # ... TLS certificates ...

    location / {
        proxy_pass         http://127.0.0.1:8080;
        proxy_set_header   Host              $host;
        proxy_set_header   X-Forwarded-For   $proxy_add_x_forwarded_for;
        proxy_set_header   X-Forwarded-Proto $scheme;
    }
}
```

The browser speaks HTTPS to nginx; nginx relays in clear to the OWL binary on the
local port. The equivalent exists for IIS (*Application Request Routing*) and
Apache (`mod_proxy`).

## 7. Going further

| Topic | Reference |
|---|---|
| Writing HTML (`HtmlNode`), escaping, htmx attributes | [The HTML workshop](45_atelier_html.en.md) (`owl learn html`) |
| REST services, routes, static files, starting the server | [REST services](40_services_rest.en.md) (`owl learn rest`) |
| Per-visitor state (typed sessions, cookie-isolated) | [Sessions](47_sessions.en.md) (`owl learn sessions`) |
| Configuration and secrets through the environment | [Environment variables](46_variables_environnement.en.md) (`owl learn env`) |
| Packaging a standalone server executable | [Packaging an application](43_packaging.en.md) (`owl learn packaging`) |
