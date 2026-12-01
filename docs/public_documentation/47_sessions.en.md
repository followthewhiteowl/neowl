# Sessions

An online application serves several visitors at once. Each has their own
state: the items in their cart, the number of pages they have viewed, the
identity they logged in under. Without a dedicated mechanism these states blend
together — one visitor's action changes what another one sees. The **session**
solves this: it gives each visitor a private data space that persists from one
request to the next.

OWL handles the session end to end: recognising the visitor, loading the data
at the start of a request, saving it at the end, transporting it by cookie. The
service code manipulates a typed structure; the plumbing stays invisible.

## Three tiers of state

An online service juggles three levels of state, and they must be told apart
carefully because confusing them leaks data between visitors.

| Tier | Scope | Lifetime | Sharing |
|---|---|---|---|
| Service global | The whole service | Server lifetime | **Shared** by all visitors |
| Session | One visitor | Across their requests | Private to that visitor |
| Request local | One request | During processing | Discarded at the end |

A **service global** is declared in the body of the service: a single copy,
common to everyone, living as long as the server. It fits a cache or a global
counter, never state that belongs to a visitor.

A **local variable** of `onRequest` is born and dies with the request. It does
not survive from one call to the next.

The **session** fills the gap between the two: state private to a visitor, kept
across that visitor's own requests, isolated from everyone else's.

### One server, many visitors

OWL serves every visitor from a single long-lived server, rather than spinning
up an isolated context per person. This choice is lighter on memory and scales
effortlessly, but it imposes a reading rule: whatever is declared in the body of
the service is **shared**, and only the session is **per visitor**. Sharing is
never implicit — it is read from the scope of the declaration.

## A typed session

OWL's session is not a bag of string keys where values are stashed at random.
It is a **declared structure**, bound to the service by the `SessionStructure`
property. Each field has a name and a type known at compile time.

```owl
ShopService is a ServiceREST
stSession    is a Structure
	nViews is an integer
END

PROPERTIES
	BaseUrl          = ["api"]
	SessionStructure = stSession
END

Visit is an HTTPOperation
	PROPERTIES
		Method     = httpGet
		Path       = ["visit"]
		Responses  = [httpOk]
		StatusCode = httpOk
	END
	PROCEDURE onRequest() : integer
		Myself..Session.nViews = Myself..Session.nViews + 1
		RESULT Myself..Session.nViews
	END
END
END
```

`Myself..Session` denotes the current visitor's session. Its fields are reached
by name: `Myself..Session.nViews`. The access is **checked at compile time** —
a typo in a field name is a compile error, not a silent bug discovered in
production:

```owl
RESULT Myself..Session.nViewz    // compile error: unknown field
```

This is the decisive advantage of typing over string keys. With a bag of
strings, `session["nViewz"]` would return an empty value without warning. Here
the compiler rejects the code before it runs, and the editor offers
autocompletion of the existing fields.

The structure may nest structures, enumerations and arrays: anything that
serialises belongs in a session.

### Deterministic defaults

On a visitor's **first call**, no session exists yet. OWL creates one, filled
with **deterministic default values**: `0` for an integer, `""` for a string,
`False` for a boolean, empty for an array. Never a surprise null value. The
session cookie is set on that first encounter, then read back on every
subsequent request.

To tell "never set" apart from "equals the default value", add a boolean
witness field or a nullable field to the structure.

## Three storage modes

Where do session data live? Three modes answer that question, with different
trade-offs. The mode is chosen with `SessionParameters..Mode`; **the service
code stays identical** regardless of the mode.

| Mode | Where data live | Server state | Size | Scaling |
|---|---|---|---|---|
| `sessionMemory` (default) | In server memory | Stateful | Unlimited | Shared store required |
| `sessionFile` | In a file on disk | Stateful | Unlimited | Shared volume required |
| `sessionCookie` | In the cookie, signed | Stateless | ~4 KB max | Immediate |

- **`sessionMemory`** keeps the data in server memory, indexed by the visitor's
  identifier. Fast, unlimited in size, but everything is lost if the server
  restarts.
- **`sessionFile`** writes the data to a file on disk
  (`.owl_sessions/<identifier>.json`). Sessions survive a restart.
- **`sessionCookie`** keeps **no state on the server**: the entire datum
  travels, serialised and signed, inside the visitor's cookie. The server can
  restart or be replaced without losing anything, which eases scaling. In
  return, a cookie cannot exceed roughly 4 KB; beyond that, the request fails
  with a clear error (HTTP 500) rather than a silent truncation.

```owl
PROPERTIES
	BaseUrl           = ["api"]
	SessionStructure  = stSession
	SessionParameters = {Mode: sessionCookie, KeyEnv: "OWL_SESSION_KEY"}
END
```

`SessionParameters` is optional: without it, the `sessionMemory` mode applies
with sensible settings. Declaring `SessionParameters` without `SessionStructure`
is a compile error — one does not configure a session that does not exist.

## Security

The session rests on one principle: the server recognises a visitor by their
cookie. That cookie is therefore a sensitive object, and OWL applies several
lines of defence.

**Transport.** The cookie is set with the `HttpOnly` flag: browser-side code
cannot read it, which shrinks the attack surface. The `SameSite=Lax` flag limits
its sending from other sites. The `Secure` flag, enabled by configuration,
restricts the cookie to encrypted connections (to disable during development over
HTTP).

**Identifier.** In the server modes (`sessionMemory`, `sessionFile`), the cookie
holds only a 32-character hexadecimal identifier drawn from a high-entropy
randomness source. Guessing a valid identifier by brute force is out of reach.

**Signature.** In `sessionCookie` mode, the entire datum is signed with a message
authentication code (HMAC-SHA256) computed from a server secret key. Changing
even a single byte of the cookie invalidates the signature: the server rejects
the tampered cookie and starts again from a blank session. Forgery is thus
impossible without knowing the key.

**The secret key.** A secret key must **never** appear in the source code. Two
sources are provided, mutually exclusive:

- `KeyEnv: "OWL_SESSION_KEY"` names an **environment variable** that the
  framework reads at startup. This is the recommended path in production: the
  secret stays out of the repository. If the variable is absent, the server
  refuses to start rather than run unprotected.
- `Key: "..."` gives the key **in clear text**. Tolerated for a mock-up or a
  local trial, it triggers a **loud warning** at compile time — a key hard-coded
  in a versioned file is a compromised secret.

In `sessionCookie` mode, declaring a key source is **mandatory**: omitting both
`KeyEnv` and `Key` is a compile error.

**Residual risk.** No mechanism eliminates the theft of a valid cookie over an
unencrypted channel, through a browser-side scripting flaw, or from a compromised
machine. This is a risk inherent to the web, mitigated here by `HttpOnly`,
`Secure` and a short lifetime. Serving the application behind HTTPS remains
essential in production.

## Limits of this version

- The session is saved only on the **success path** of a request. A request
  interrupted by an error does not persist its session changes.
- The session is **per service**. Each `ServiceREST` has its own; sharing a
  session across several services of the same project is a future evolution.

## Further reading

| Topic | Reference |
|---|---|
| REST services | [`40_services_rest.en.md`](40_services_rest.en.md) |
| Environment variables | [`46_variables_environnement.en.md`](46_variables_environnement.en.md) |
| The `projet.owl` file | [`24_projet.en.md`](24_projet.en.md) |

For the exact signature of a property or a constant, refer to the symbol's
reference documentation.
