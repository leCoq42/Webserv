# A Location's root replaces its prefix

A **Location**'s `root` behaves like nginx's `alias`, not nginx's `root`: the Location prefix is removed from the **Request target** and the rest is mapped under the **Document root**, so `location /uploads { root html/uploads; }` serves `/uploads/a.txt` from `html/uploads/a.txt`. We kept this because every existing config is written this way, and we applied the same rule to Locations without their own `root`: `/hoi/x` maps to `<Server root>/x`.

## Considered Options

- **nginx `root` semantics (append the whole Request target):** rejected. It would turn `/uploads/a.txt` into `html/uploads/uploads/a.txt` and break `basic_config.txt`.
- **Strip the prefix only in some cases (the old `swap_out_root` behaviour):** dropped. Whether the prefix was stripped depended on the target's parent-path length and extension, so the same Location could map two targets inconsistently.
