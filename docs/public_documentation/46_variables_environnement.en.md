# Environment variables

An application often reads its configuration from outside its source code:
a server address, a database name, credentials, an API key. Hard-coding these
values is bad practice — they differ from one machine to another, and a secret
written in clear text inside a versioned file is a compromised secret. The
recommended approach is to read them from the system **environment**: the same
binary behaves differently depending on the variables defined around it, with
no recompilation.

## Reading a variable

`SysEnvironmentVariable` reads the value of a system environment variable.

```owl
host is a string = SysEnvironmentVariable("DB_HOST")
```

Three simple rules:

- **Exact match** on the name. `SysEnvironmentVariable("DB")` does not return
  the value of `DB_HOST`: only a variable named exactly `DB` is looked up.
- Only the **value** is returned, never the `NAME=VALUE` pair.
- If the variable is **absent**, the result is an empty string — unless a
  fallback value is given as the second argument.

## Default value

The second argument acts as a fallback when the variable does not exist. Handy
for configuration that has a sensible default.

```owl
host is a string = SysEnvironmentVariable("DB_HOST", "localhost")
port is an integer = StringToInteger(SysEnvironmentVariable("DB_PORT", "5432"))
```

A secret, on the other hand, has no sensible fallback: its absence is a
configuration error best caught early.

```owl
key is a string = SysEnvironmentVariable("API_KEY")
IF key = "" THEN
	Trace("API_KEY is not set — define the environment variable before launching.")
ELSE
	Trace("Connecting to " + host + ":" + port)
END
```

## What about configuration files?

Reading the environment covers secrets and the few settings that vary from one
deployment to another. For more structured configuration, the file-reading
natives are still available: `INILit` for an `.ini` file, `JSONDésérialise` to
turn a JSON document into a typed structure. The usual split: secrets in the
environment, the rest in a configuration file read at startup.

## Further reading

| Topic | Reference |
|---|---|
| Input/output and encoding | [`26_encodage_et_io.en.md`](26_encodage_et_io.en.md) |
| The `projet.owl` file | [`24_projet.en.md`](24_projet.en.md) |

For the exact signature of a native, refer to the symbol's reference
documentation.
