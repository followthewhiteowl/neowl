# Telemetry

The language ships with **application observability** ready to use: once
enabled, it measures the behavior of the program on its own (time spent in
each procedure, number of calls, anomalies, characteristics of the machine)
and exports those measurements in the standard **OTLP** format (OpenTelemetry
over HTTP+JSON) to a collector. No library to add: the collector is chosen by
an address, the rest wires itself up.

Telemetry is **disabled by default** and **anonymous** as long as no identity
is set (see § 4). It is put in place in two equivalent ways: **declaratively**
in `project.owl`, or **by code** with the functions of the **Telemetry** family
(`TelemetryConfigure`, `TelemetryEnable`, …).
Like the rest of the language, every symbol is **bilingual** FR/EN; the
canonical French forms (`TélémétrieActive`, `Capture`, `Serveur`…) are listed
at the end of the sheet.

## Overview: four layers

From the measurement taken inside the program to the chart on screen, the data
crosses four layers. Only the first two belong to the language; the next two
are the **standard** observability ecosystem, assembled and operated at the
user's own choice.

```
OWL (native)  ──OTLP──▶  Collector  ──▶  Backend (Prometheus)  ──▶  Dashboard (Grafana)
└ our perimeter ┘ boundary └───────── standard ecosystem, free choice ───────────┘
```

1. **OWL (native)** — the language measures on its own (time, calls, anomalies,
   hardware), aggregates the measurements and exposes the collection
   configuration (§ 1 to 4).
2. **OTLP (the boundary)** — OWL emits those measurements in the **standard**
   OTLP/HTTP+JSON format. **OWL's responsibility stops here** (§ 5).
3. **The collection** — a collector receives the OTLP and routes it to a
   time-series backend, for example Prometheus (§ 6).
4. **The exploitation** — a dashboard, for example Grafana, reads the backend
   and shows the measurements (§ 7).

The sections that follow detail each layer in this order.

## 1. What is collected

The collection **scope** is composed with the `Capture` enumeration, whose
values are **combinable** with `+`. Three flags, picked à la carte:

| Value | What it captures |
|-------|------------------|
| `treatmentTimes` | Execution time of procedures, as a histogram, with a counter of the number of calls. |
| `anomalies` | Runtime anomalies (runtime errors), counted as a metric. |
| `hardware` | **Aggregated** characteristics of the host machine, attached to the measurements as resource attributes (see below). |

```owl
scope is an integer = treatmentTimes + anomalies + hardware
```

Only the requested flags are measured. A scope of `0` (no flag) collects
nothing, even with telemetry active. At rest — as long as telemetry is not
active — collection has a **zero cost**: no measurement is taken and no sending
thread runs.

With the `hardware` flag, the runtime attaches the following resource attributes
to the measurements, when available on the platform:

| Resource attribute | Content |
|---------------------|---------|
| `host.arch` | Processor architecture, normalized (`amd64`, `arm64`, `x86`, `arm32`). |
| `os.description` | Human-readable description of the operating system (name and version). |
| `host.cpu.count` | Number of logical processor cores. |
| `host.memory.total` | Total machine memory, in bytes. |

These attributes are deliberately **non-identifying**: no machine name, network
address or serial number is emitted. Telemetry stays anonymous (§ 4) even with
the `hardware` flag. An attribute unavailable on the platform is simply omitted,
without incident.

## 2. Declarative setup in `project.owl`

The `Telemetry` field of the `is a Project` block describes the configuration
once for the whole application. Set with `Enabled = True`, it **starts
telemetry at project launch**, before the startup code — nothing else to write.

Two equivalent spellings, as preferred. In a **grouped literal**, between
braces:

```owl
// project.owl
MyApplication is a Project
	PROPERTIES
		Languages = [languageFrench]
		Telemetry = {
			Server      = "https://otel.internal:4318",
			Service     = "billing",
			Environment = "production",
			Capture     = treatmentTimes + anomalies + hardware,
			Enabled     = True
		}
	END
END
```

As a **cascade**, one sub-field per line with the property operator `..`:

```owl
// project.owl
MyApplication is a Project
	PROPERTIES
		Languages             = [languageFrench]
		Telemetry..Server      = "https://otel.internal:4318"
		Telemetry..Service     = "billing"
		Telemetry..Environment = "production"
		Telemetry..Capture     = treatmentTimes + anomalies
		Telemetry..Enabled     = True
	END
END
```

The two forms mix: a literal sets the whole collection of fields at once, a
later cascade adjusts only one targeted sub-field. Omitted fields keep their
default value. The `project.owl` file and the `is a Project` block are
described in detail in [The project.owl file](24_projet.en.md).

### The fields of `TelemetrySettings`

The `Telemetry` field carries an instance of the `TelemetrySettings` type,
whose fields apply both to the declarative form and to configuration by code
(§ 3):

| Field | Role | Default |
|-------|------|---------|
| `Server` | Base address of the OTLP collector (e.g. `"https://otel.internal:4318"`). | `""` |
| `Service` | Name of the reported service (resource attribute `service.name`). | `""` |
| `Environment` | Deployment environment (attribute `deployment.environment`). | `""` |
| `Capture` | Collected scope, combination of `Capture` constants. | `0` |
| `Enabled` | Desired state at startup. At `True`, starts at project launch. | `False` |
| `Proxy` | Explicit proxy for sending. Empty = environment variables. | `""` |
| `NoProxy` | Explicit proxy exclusions. Empty = environment variables. | `""` |
| `CACertificate` | Path to a PEM file of a certificate authority to validate the collector over TLS. Empty = public authorities. | `""` |

## 3. Activation by code

When activation must depend on a condition (an environment variable, a launch
argument), the same configuration is set at execution time. The
`TelemetrySettings` type is filled by properties, then `TelemetryConfigure`
applies it and `TelemetryEnable` starts the collection:

```owl
cfg is a TelemetrySettings
cfg..Server      = "https://otel.internal:4318"
cfg..Service     = "billing"
cfg..Environment = "production"
cfg..Capture     = treatmentTimes + anomalies
TelemetryConfigure(cfg)
TelemetryEnable()
```

Each `TelemetryConfigure` **fully replaces** the previous configuration: the
fields not set fall back to their default value. `TelemetryEnable` is
**idempotent** — called while telemetry is already running, it does nothing.

The rest of the life cycle:

| Function | Effect |
|----------|--------|
| `TelemetryEnable` | Arms automatic collection and starts sending to the collector. |
| `TelemetryDisable` | Stops collection and sending (back to zero cost). |
| `TelemetryIsEnabled` | Returns `True` if telemetry is active, `False` otherwise. |
| `TelemetryFlush` | Forces an immediate send of the pending measurements, without waiting for the automatic cycle. |

```owl
IF TelemetryIsEnabled() THEN
	TelemetryFlush() // empties the queue before a clean stop
	TelemetryDisable()
END
```

## 4. Privacy

Two guarantees by default:

- **Disabled by default**: without `Enabled = True` or a call to
  `TelemetryEnable`, nothing is collected or sent. Activation is an explicit
  choice.
- **Anonymous by default**: no user identity accompanies the measurements. To
  associate an identifier with the events — in order to correlate the activity
  of the same account, for example — the explicit opt-in
  `TelemetryIdentifyUser` is required:

```owl
TelemetryIdentifyUser("batch-account-07")
```

The identity set this way is memorized and reapplied at each reconfiguration.
As long as this function is not called, the measurements stay anonymous.

## 5. The OTLP boundary

> **Responsibility boundary.** OWL produces and emits measurements in the
> standard OTLP format, and nothing more. Everything that comes next —
> receiving, storing, querying, displaying — belongs to the observability
> ecosystem, assembled and operated freely by the user. OWL prescribes neither
> collector, nor backend, nor dashboard: it speaks a public protocol, period.

Export follows the **OTLP over HTTP** protocol with a JSON body. Being a
standard, telemetry plugs as is into any compatible collector: an OpenTelemetry
collector, or an observability platform that exposes an OTLP entry point. Only
the collector address changes, via the `Server` field; the emitted format stays
the same.

Concretely, with the `treatmentTimes` scope, OWL emits a counter
`owl.traitement.appels` (number of calls per procedure) and a histogram
`owl.traitement.duree` (execution time). The `anomalies` scope adds an anomaly
counter. Each measurement is accompanied by the resource attributes (service,
environment, and — with the `hardware` flag — the aggregated characteristics of
the machine, cf. § 1).

For a collector behind a corporate proxy or protected by a private certificate
authority, three fields cover the usual cases:

```owl
cfg is a TelemetrySettings
cfg..Server        = "https://otel.internal:4318"
cfg..Service       = "billing"
cfg..Capture       = treatmentTimes
cfg..Proxy         = "http://proxy.internal:3128"
cfg..NoProxy       = "localhost,.internal"
cfg..CACertificate = "certs/ca-internal.pem"
TelemetryConfigure(cfg)
TelemetryEnable()
```

Left empty, `Proxy` and `NoProxy` fall back on the usual proxy environment
variables; an empty `CACertificate` relies on the public certificate
authorities. At each send, the runtime adds on its own the application version
and the host system type (`os.type`) as resource attributes; the detailed
hardware characteristics are added only if the scope includes the `hardware`
flag (§ 1).

## 6. The collection

Downstream of the OTLP boundary, a **collector** receives the flow emitted by
OWL and routes it to a time-series **backend**. A common setup: an
OpenTelemetry Collector receiving OTLP, exporting to Prometheus.

A ready-to-use demo package is distributed separately: it brings up the full
chain (collector, series store, dashboard) via `docker compose`, with its own
instructions. Rather than reproducing that configuration here, two points
deserve the attention of anyone wiring a collector for an OWL application:

- **Delta temporality.** OWL emits its metrics with *delta* temporality — each
  send carries the difference since the previous one — whereas Prometheus
  reasons in cumulative counters that go up. A `delta_to_cumulative` processor
  in the collector bridges the two: it accumulates the deltas of successive
  runs into cumulative series, which makes the `rate` and `histogram_quantile`
  functions usable across several launches.
- **Series names on the Prometheus side.** The duration histogram, emitted
  under the name `owl.traitement.duree` with a unit in microseconds, appears on
  the Prometheus side as `owl_traitement_duree_microseconds_bucket`, `_sum` and
  `_count`: dots become underscores and the unit is suffixed to the name. The
  call counter follows the same naming rule (`owl_traitement_appels`).

## 7. The exploitation

Last layer: a **dashboard** reads the backend and shows the measurements. The
demo package distributed separately provisions a Grafana dashboard wired to
Prometheus, which displays calls per procedure, throughput, p50 / p95 durations,
anomalies and resource attributes, with a preview of the rendering.

The end-to-end walkthrough, detailed in the package's instructions, boils down
to three gestures: `docker compose up` to bring up the chain, a few launches of
the demo project to feed it, then opening Grafana to read the result.

## French aliases

**Type**

| EN canon | FR canon |
|----------|----------|
| `TelemetrySettings` | `TélémétrieParamètres` |

**Fields of `TelemetrySettings`**

| EN canon | FR canon |
|----------|----------|
| `Server` | `Serveur` |
| `Service` | `Service` |
| `Environment` | `Environnement` |
| `Capture` | `Capture` |
| `Enabled` | `Activée` |
| `Proxy` | `Proxy` |
| `NoProxy` | `SansProxy` |
| `CACertificate` | `CertificatCA` |

**`Capture` enumeration**

| EN canon | FR canon |
|----------|----------|
| `treatmentTimes` | `tempsTraitements` |
| `anomalies` | `anomalies` |
| `hardware` | `matériel` |

**Functions**

| EN canon | FR canon |
|----------|----------|
| `TelemetryConfigure` | `TélémétrieConfigure` |
| `TelemetryEnable` | `TélémétrieActive` |
| `TelemetryDisable` | `TélémétrieDésactive` |
| `TelemetryIsEnabled` | `TélémétrieEstActive` |
| `TelemetryIdentifyUser` | `TélémétrieIdentifieUtilisateur` |
| `TelemetryFlush` | `TélémétrieEnvoie` |

See also: [The project.owl file](24_projet.en.md), [Logging](44_journalisation.en.md).
