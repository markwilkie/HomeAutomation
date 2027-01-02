// Renovate, self-hosted on wyse: keeps every Docker image pin current
// (plan and decisions: markwilkie/HomeAutomation#39).
//
// Deployed by ../setup-renovate.sh (copied to /mnt/data/appdata/renovate/),
// run by run.sh from cron. Edit here, commit, re-run setup-renovate.sh.
//
// Rules agreed with Mark 2026-12-13:
// - Every image is pinned as repo:version@sha256:digest (step 1 of #39).
// - Patch, minor and digest updates merge on their own, unless the
//   breaking-change reviewer (reviewer.py, step 5, live since 2026-12-14)
//   flags them. The reviewer does the merging, not Renovate.
// - Always wait for Mark: Home Assistant, the radio stack (Zigbee2MQTT,
//   Z-Wave JS UI, Matter server, OTBR, the dongle flasher), every major.
// - Merging only changes the pin in git. Nothing is applied to wyse until
//   upgrade.sh runs (step 4), on purpose.
// - Only Docker: images in setup scripts, Dockerfiles, compose files, plus
//   the two versions that define an image (Claude Code in claude-helper,
//   the WhatsApp gateway's upstream tag). App dependencies (pip, npm) are
//   out of scope.

// Renovate's own automerge stays off: reviewer.py is the gate and merges the
// PRs it finds "probably fine" that don't wait for Mark (sources.json "merge").
const AUTOMERGE = false;

const WAIT_FOR_MARK = 'waits-for-mark';

module.exports = {
  platform: 'github',
  repositories: [
    'markwilkie/HomeAutomation',
    'markwilkie/kindle-highlights',
    'markwilkie/personal-shopper',
    'markwilkie/restaurant-finder',
    'markwilkie/RaceTimes',
    'markwilkie/TripTracker',
  ],
  // Config lives here, not in each repo: no onboarding PRs.
  onboarding: false,
  requireConfig: 'optional',

  enabledManagers: ['dockerfile', 'docker-compose', 'custom.regex'],
  dependencyDashboard: { enabled: true, title: 'Renovate: image updates (wyse)' },
  // Not Mend's default author address (Renovate warns: that account belongs
  // to Mend). Commits show as unverified, which is expected.
  gitAuthor: 'Renovate on wyse <renovate@wyse.invalid>',
  labels: ['renovate'],
  prConcurrentLimit: 0,
  prHourlyLimit: 0,
  // Pins already carry digests (step 1); don't add them to anything else
  // (local images like racetimes:local have no registry to pin against).
  pinDigests: false,
  fetchChangeLogs: 'pr',
  automerge: false,
  automergeType: 'pr',

  customManagers: [
    {
      // Any repo:version@sha256:digest in a shell script: setup scripts'
      // IMAGE=, compose files and Dockerfiles written by heredoc, and
      // one-off `docker run` helpers.
      customType: 'regex',
      managerFilePatterns: ['/(^|/)[^/]+\\.sh$/'],
      matchStrings: [
        '(?<depName>[a-z0-9][a-z0-9._/-]*[a-z0-9]):(?<currentValue>[A-Za-z0-9][A-Za-z0-9._-]*)@(?<currentDigest>sha256:[a-f0-9]{64})',
      ],
      datasourceTemplate: 'docker',
    },
    {
      // claude-helper's image is defined by its Claude Code version; the
      // setup script's value is the one used (passed as --build-arg).
      customType: 'regex',
      managerFilePatterns: [
        '/(^|/)setup-claude-helper\\.sh$/',
        '/(^|/)claude-helper/Dockerfile$/',
      ],
      matchStrings: [
        'CLAUDE_CODE_VERSION="(?<currentValue>[0-9][^"]*)"',
        'ARG CLAUDE_CODE_VERSION=(?<currentValue>[0-9]\\S*)',
      ],
      depNameTemplate: '@anthropic-ai/claude-code',
      datasourceTemplate: 'npm',
    },
    {
      // The WhatsApp gateway is built from this upstream release, plus
      // local patches (mcp-whatsapp-patches/).
      customType: 'regex',
      managerFilePatterns: ['/(^|/)setup-mcp-gateway-whatsapp\\.sh$/'],
      matchStrings: ['PINNED_REF="(?<currentValue>v[^"]+)"'],
      depNameTemplate: 'Sealjay/mcp-whatsapp',
      datasourceTemplate: 'github-tags',
    },
  ],

  packageRules: [
    {
      description: 'Patch, minor and digest updates merge on their own (the reviewer merges them, step 5)',
      matchUpdateTypes: ['patch', 'minor', 'digest'],
      automerge: AUTOMERGE,
    },
    {
      description: 'Majors always wait for Mark',
      matchUpdateTypes: ['major'],
      automerge: false,
      addLabels: [WAIT_FOR_MARK],
    },
    {
      description: 'Home Assistant and the radio stack wait for Mark on every update',
      matchPackageNames: [
        'ghcr.io/home-assistant/home-assistant',
        'ghcr.io/koenkk/zigbee2mqtt',
        'zwavejs/zwave-js-ui',
        'ghcr.io/matter-js/matterjs-server',
        'openthread/border-router',
      ],
      automerge: false,
      addLabels: [WAIT_FOR_MARK],
    },
    {
      description: 'Legacy OTBR image and the dongle flasher: a version change waits; a same-tag rebuild goes with the routine base images (Mark, 2026-12-14)',
      matchPackageNames: ['openthread/otbr', 'ewelink/sonoff-dongle-flasher'],
      matchUpdateTypes: ['major', 'minor', 'patch'],
      automerge: false,
      addLabels: [WAIT_FOR_MARK],
    },
    {
      description: 'HA monthly releases (YYYY.MM) carry backward-incompatible changes: one PR per release, never grouped',
      matchPackageNames: ['ghcr.io/home-assistant/home-assistant'],
      separateMinorPatch: true,
    },
    {
      description: 'Python and 0.x packages: patch updates in their own PR, so they can merge while the minor waits (dry run 2026-12-14 offered only 3.12 -> 3.15)',
      matchPackageNames: ['python', 'triliumnext/trilium', 'Sealjay/mcp-whatsapp'],
      separateMinorPatch: true,
    },
    {
      description: 'Python minor (3.12 -> 3.13) can break installed packages: wait',
      matchPackageNames: ['python'],
      matchUpdateTypes: ['minor'],
      automerge: false,
      addLabels: [WAIT_FOR_MARK],
    },
    {
      description: '0.x versions (Trilium): a minor bump is a breaking release by semver convention',
      matchCurrentVersion: '/^v?0\\./',
      matchUpdateTypes: ['minor'],
      automerge: false,
      addLabels: [WAIT_FOR_MARK],
    },
    {
      description: 'Playwright base must match the playwright package in RaceTimes requirements.txt: wait',
      matchPackageNames: ['mcr.microsoft.com/playwright/python'],
      matchUpdateTypes: ['patch', 'minor', 'major'],
      automerge: false,
      addLabels: [WAIT_FOR_MARK],
    },
    {
      description: 'Upstream source with local patches: a new release may not take them',
      matchPackageNames: ['Sealjay/mcp-whatsapp'],
      automerge: false,
      addLabels: [WAIT_FOR_MARK],
    },
    {
      description: 'Matter server image has no OCI source label: point release notes at its repo',
      matchPackageNames: ['ghcr.io/matter-js/matterjs-server'],
      sourceUrl: 'https://github.com/matter-js/matterjs-server',
    },
    // ---- Grouping (Mark, 2026-12-14). One verdict per PR, so a group only holds
    // updates that may merge on their own; anything that waits stays its own PR.
    {
      description: 'Routine base images: one PR per repo (cleared by rules: patches, same-major Node, helper alpine, rebuilds)',
      matchPackageNames: ['node', 'alpine', 'openthread/otbr', 'ewelink/sonoff-dongle-flasher'],
      matchUpdateTypes: ['patch', 'minor', 'digest'],
      groupName: 'base images (routine)',
      groupSlug: 'base-images-routine',
    },
    {
      description: 'Python rebuilds (same version) go with the routine base images',
      matchPackageNames: ['python'],
      matchUpdateTypes: ['digest'],
      groupName: 'base images (routine)',
      groupSlug: 'base-images-routine',
    },
    {
      description: 'Python patches and rebuilds: their own routine PR. Renovate always splits patches into a separate branch when separateMinorPatch is on (needed so they are not stuck behind the dashboard-gated minor); dry run 2026-12-14',
      matchPackageNames: ['python'],
      matchUpdateTypes: ['patch'],
      groupName: 'Python patches (routine)',
      groupSlug: 'python-routine',
    },
    {
      description: 'Routine services: one PR per repo, separate from base images so a flagged service does not hold them back',
      // Claude Code (claude-helper) gets its own PR: it changes often and its review
      // held up Caddy and Mosquitto security fixes here (#43, 2027-01-02).
      matchPackageNames: ['caddy', 'nginx', 'eclipse-mosquitto', 'renovate/renovate'],
      matchUpdateTypes: ['patch', 'minor', 'digest'],
      groupName: 'services (routine)',
      groupSlug: 'services-routine',
    },
    {
      description: 'Majors and Python minors: no PR until ticked on the dependency dashboard (they show there and in the Saturday "Image updates" email)',
      matchUpdateTypes: ['major'],
      dependencyDashboardApproval: true,
    },
    {
      description: 'Python minor (3.12 -> 3.15): ticked on the dashboard like a major',
      matchPackageNames: ['python'],
      matchUpdateTypes: ['minor'],
      dependencyDashboardApproval: true,
    },
  ],
};
