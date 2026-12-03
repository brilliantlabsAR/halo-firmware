# Security policy

## Reporting a vulnerability

**Please do not report security issues in public issues, pull requests, or
community channels.**

Report them privately through GitHub:
**[Report a vulnerability](https://github.com/brilliantlabsAR/halo-firmware/security/advisories/new)**
(also reachable from this repository's **Security** tab). The report is
visible only to you and the maintainers, and we use the same thread to work
through the fix with you.

A useful report includes:

- The firmware version, and whether it is a release build or self-built.
- What an attacker can do, and what they need to do it: physical access,
  Bluetooth range, an existing pairing with the device, or a malicious app
  or file.
- Steps to reproduce, or a proof of concept.
- Anything you already know about the cause or a possible fix.

## What to expect

We are a small team, so please allow for these timelines:

| Step | Target |
| --- | --- |
| Acknowledgement of your report | within 7 days |
| Initial assessment (accepted, declined, or more information needed) | within 14 days |
| Fix released | within 90 days of the report |

We will keep you updated in the advisory thread as the fix progresses, and
tell you if a timeline needs to change.

## Disclosure

We follow coordinated disclosure. We ask that you keep the details private
until a fix has been released, or until 90 days after your report, whichever
comes first. If an issue needs longer, we will explain why and agree a date
with you.

Fixes ship in a firmware release, which is delivered to devices over the air
through the mobile app and published on the
[Releases](https://github.com/brilliantlabsAR/halo-firmware/releases) page.
Once the fix is available we publish a GitHub security advisory and note the
fix in [`CHANGELOG.md`](CHANGELOG.md). We credit reporters in the advisory
unless you would rather stay anonymous.

## Supported versions

Security fixes are made to the latest release only. Please check that an
issue reproduces on the
[latest release](https://github.com/brilliantlabsAR/halo-firmware/releases/latest)
before reporting.

## Scope

In scope is everything in this repository: the application firmware, the
bootloader configuration, the Bluetooth and over-the-air update paths, and
the Lua runtime.

Not a vulnerability:

- Owners building and flashing modified firmware to their own device. This
  is a supported workflow, described in the [README](README.md).

Issues in upstream projects (Zephyr, MCUboot, vendor SDKs) are best reported
to those projects, but we would still like to hear about them if they affect
Halo. If you are unsure whether something belongs here, report it here and
we will route it.

## Research guidelines

We welcome good-faith security research and will not pursue legal action
against researchers who:

- Test only on devices they own or have permission to test.
- Do not access, modify, or retain other people's data.
- Report privately and give us reasonable time to fix the issue before
  publishing.

We do not run a bug bounty programme at this time.
