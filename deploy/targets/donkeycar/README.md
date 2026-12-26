# DonkeyCar Deployment Bundle

## Create a PiRacer host

Complete [setup](../../../README.md#setup) on the workstation. The CLI uses
Git, SSH and rsync. The Pi needs an accessible SSH account with sudo for
systemd and an existing DonkeyCar environment. The [startup script](app/automa_drive.sh)
runs `/home/piracer/env/bin/python` with the default Pi home.

Run from the repository root. Add `--dry-run` to preview creation or an update
without writing files or connecting to the Pi.

```sh
./cli/automa hosts create --name piracer --provider picar --url http://piracer.local:8887
./cli/automa hosts status --name piracer --long
./cli/automa hosts run --name piracer --observe-only --num-decisions 10
```

Create the host once. Creation installs the harness, enables
`automa-donkey.service` at boot, deploys the controller release, restarts the
service and verifies each step in manual mode. A failed install can leave
transferred files on the Pi.

Creation records the SSH target from `--ssh-target`, `PI_HOST` or the URL
hostname with user `piracer`, in that order. It records the home directory from
`--pi-home`, `PI_HOME` or `/home/piracer`. Updates and deletion reuse these values.

## Update or stop the host

For later controller changes, deploy the new release and restart the service
to verify that it loaded the staged plugins.

```sh
./cli/automa hosts update --name piracer --restart
```

Each step uses its [saved selection](../../../README.md#changing-plugins)
with current catalog specs and configs, or its default. Saving changes local
staging. The next update ships it to the Pi.

To enable the handheld controller, pass `--drive-args=--js` at creation or
on an update with `--restart`. Pass `--drive-args=` to clear the setting.
Omitting the option preserves existing arguments in
`/home/piracer/.config/automa/donkey.env`, outside the app sync.

- `hosts stop --name piracer` ends the run and leaves the service running.
- `hosts restart --name piracer --observe-only` restarts the process and starts
  a passive run. A movement-enabled run needs `--num-decisions N` or `--unbounded`.
- `hosts delete --name piracer` stops and disables the service and removes
  local host data. The harness stays on the Pi. If the remote stop fails,
  `--force` removes the local record even though the service may still be running.

## Local To Remote Mapping

`hosts create` syncs the following directories. `hosts update` only deploys the
controller release. To reinstall a changed harness, vendor patch or service,
retain any local host data you need before deleting and recreating the host.

| Local source | Default destination on the Pi |
| --- | --- |
| [app/](app/) | `/home/piracer/mycar/` |
| Generated `vendor/donkeycar/` | `/home/piracer/projects/donkeycar/` |
| [systemd/](systemd/) | `/home/piracer/.config/automa/systemd/` and the installed service |

App sync excludes `data/`, `logs/`, `*.pid`, `autonomy/`, `implementations/`
and `runtime/`. Under `mycar/`, releases live in `runtime/controller-releases/`
and each step loads `runtime/<step>/active.json`.

## DonkeyCar Vendor Source

`hosts create` prepares the ignored vendor checkout from
[donkeycar-vendor.json](donkeycar-vendor.json) and the
[local patch](patches/waveshare-donkeycar-local.patch). Edit those inputs
because the CLI can replace the generated checkout.

## Optional local frontend

Run `./frontend/donkeycar/start.sh` from the repository root and open
[localhost:8088](http://localhost:8088/). Set `FRONTEND_PORT` to change the
local port. The default Pi backend is `http://piracer.local:8887`.
