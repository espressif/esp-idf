# ESP-IDF CI

- [ESP-IDF CI](#esp-idf-ci)
  - [`idf-ci` Documentation](#idf-ci-documentation)
  - [General Workflow](#general-workflow)
    - [Triggering a Detached Pipeline Manually](#triggering-a-detached-pipeline-manually)
  - [Dynamic Build and Test Pipelines](#dynamic-build-and-test-pipelines)
  - [MR Labels](#mr-labels)
    - [What if Expected Jobs Are Not Created?](#what-if-expected-jobs-are-not-created)
    - [Supported MR Labels](#supported-mr-labels)
  - [Developing With `rules.yml`](#developing-with-rulesyml)
    - [General Concepts](#general-concepts)
    - [Adding a New Job, Rule, or `if` Anchor](#adding-a-new-job-rule-or-if-anchor)
    - [Naming Conventions](#naming-conventions)
  - [Manifest File (`.build-test-rules.yml`)](#manifest-file-build-test-rulesyml)
    - [Bypassing Dependency-Based Selection](#bypassing-dependency-based-selection)
  - [Reusable Shell Script `tools/ci/utils.sh`](#reusable-shell-script-toolsciutilssh)
  - [Build System v2 Nightly Pipeline](#build-system-v2-nightly-pipeline)
  - [Revision Marker Naming Rules](#revision-marker-naming-rules)

## `idf-ci` Documentation

ESP-IDF CI builds, tests, and artifact management are powered by [idf-ci](https://docs.espressif.com/projects/idf-ci/en/latest/). Useful references:

- [Documentation Home](https://docs.espressif.com/projects/idf-ci/en/latest/)
- [Configuration Guide](https://docs.espressif.com/projects/idf-ci/en/latest/guides/idf-ci-configuration.html) & [`.idf_ci.toml` Reference](https://docs.espressif.com/projects/idf-ci/en/latest/references/ci-config-file.html)
- [Dynamic GitLab Pipeline](https://docs.espressif.com/projects/idf-ci/en/latest/explanations/dynamic-gitlab-pipeline.html)
- [GitLab Artifacts (S3/Minio)](https://docs.espressif.com/projects/idf-ci/en/latest/explanations/gitlab-artifacts.html)
- [CLI Usage](https://docs.espressif.com/projects/idf-ci/en/latest/guides/cli.html) & [CLI Commands Reference](https://docs.espressif.com/projects/idf-ci/en/latest/references/cli-commands.html)
- [GitLab Environment Variables](https://docs.espressif.com/projects/idf-ci/en/latest/references/gitlab-env-vars.html)
- [Pytest Markers](https://docs.espressif.com/projects/idf-ci/en/latest/guides/pytest-markers.html)
- [Build Config File (`.idf_build_apps.toml`)](https://docs.espressif.com/projects/idf-ci/en/latest/references/build-config-file.html) & [Test Config File (`pytest.ini`)](https://docs.espressif.com/projects/idf-ci/en/latest/references/test-config-file.html)
- [Local Preview](https://docs.espressif.com/projects/idf-ci/en/latest/guides/local-preview.html)

## General Workflow

1. Push your branch to the remote repository.
2. Create an MR and add any needed MR labels (optional).
3. A `detached` merge request pipeline is created automatically.
4. Pushing new commits triggers a new pipeline automatically.

### Triggering a Detached Pipeline Manually

Go to the MR page -> **Pipelines** tab -> click **Run pipeline**.

If the **Pipelines** tab is not shown (rarely, when no merge request pipeline has been created yet), trigger one via the GitLab API:

```shell
curl -X POST --header "PRIVATE-TOKEN: [YOUR PERSONAL ACCESS TOKEN]" \
  [GITLAB_SERVER]/api/v4/projects/103/merge_requests/[MERGE_REQUEST_IID]/pipelines
```

## Dynamic Build and Test Pipelines

`generate_build_child_pipeline` discovers apps and generates child pipelines separately per toolchain/variant:

- **GCC (`build_child_pipeline`)**: Uses `build_child_pipeline.yml` and `*_apps.txt`. Only this standard GCC pipeline includes `tools/ci/dynamic_pipelines/templates/additional_jobs.yml` (app size metrics report and `presigned.json` generation after all GCC build shards finish, including when a shard fails).
- **Clang (`build_child_pipeline_clang`)**: Uses `build_child_pipeline_clang.yml`, `*_apps_clang.txt`, `IDF_TOOLCHAIN=clang`, and the `clang` artifact namespace so Clang artifacts do not overwrite GCC firmware. Clang target tests are generated separately with `test_child_pipeline_clang.yml`.
- **buildv2 (`build_child_pipeline_buildv2`)**: Enabled by the `buildv2` MR label, the `BOT_LABEL_BUILDV2` variable or a schedule with `SCHEDULED_BUILDV2` set to `true` (see [Build System v2 Nightly Pipeline](#build-system-v2-nightly-pipeline)). Runs GCC-only discovery with `IDF_BUILD_V2=1`, producing `buildv2_child_pipeline.yml` and `*_apps_buildv2.txt` under the `buildv2` artifact namespace.

Manifest `supported_toolchains` controls which toolchains build an app:

- Omitted or `[gcc]`: GCC only
- `[gcc, clang]`: both GCC and Clang
- `[clang]`: Clang only

Automatic test collection respects manifest build and test eligibility (including `disable_test`). Selecting all cases bypasses dependency-change filtering only, not manifest eligibility. When no apps are discovered, the child pipeline runs only `fake_pass`.

For full details, see the [Dynamic GitLab Pipeline](https://docs.espressif.com/projects/idf-ci/en/latest/explanations/dynamic-gitlab-pipeline.html) documentation.

## MR Labels

### What if Expected Jobs Are Not Created?

1. **Check file patterns / manifest rules**: If a job did not run for your changed files, prefer updating the `pattern` in `.gitlab/ci/rules.yml` or the app's `.build-test-rules.yml` rather than relying on MR labels.
2. **Use MR labels sparingly**: Add MR labels only when you need to trigger optional jobs or override default filtering.

### Supported MR Labels

**Defined in `.gitlab/ci/rules.yml`:**

- `build`: run build and build-check jobs
- `buildv2`: run the `buildv2` (`IDF_BUILD_V2=1`) child pipeline
- `docker`: run Docker image build jobs
- `host_test`: run host test jobs
- `macos` / `macos_test`: run macOS build/test jobs (`macos_test` is kept for backward compatibility)
- `nvs_coverage`: run NVS coverage host test
- `oss_scanner`: build the OSS Scanner image and run its selftest (also runs on master pushes)
- `submodule`: run submodule test jobs
- `windows`: run Windows build system pytest jobs
- `upload_cache`: enable manual submodule cache upload job
- `For Maintainers: Only Build Tests`: skip target test jobs and only run build tests

**Other CI & shared-template labels:**

- `app_size_metrics_full_report`: generate the HTML app size metrics report for all apps against the MR base commit
- `auto-translate::full`: classify doc changes and run full/incremental auto-translation (see [README_auto_translate.md](./README_auto_translate.md))
- `auto-translate::incremental`: run incremental doc auto-translation only (see [README_auto_translate.md](./README_auto_translate.md))
- `build_docs` / `docs`: run documentation build jobs
- `docs_full`: trigger a full docs build regardless of changed files
- `ccache::recache`: force ccache refresh for build jobs
- `integration_test`: run integration tests
- `BUILD_AND_TEST_ALL_APPS`: bypass changed-file dependency filtering and build/test all eligible apps (handled by `idf-ci`)

## Developing With `rules.yml`

### General Concepts

- **`pattern`**: A list of file globs. A job runs if changed files in the MR match any pattern:

  ```yaml
  .patterns-c-files: &patterns-c-files
    - "**/*.{c,C,cpp}"
    - "**/*.{h,H,hpp}"
  ```

- **`label`**: An `if` anchor matching MR labels (or legacy `BOT_LABEL_*` variables):

  ```yaml
  .if-label-build: &if-label-build
    if: '$BOT_LABEL_BUILD || $CI_MERGE_REQUEST_LABELS =~ /^(?:[^,\n\r]+,)*build(?:,[^,\n\r]+)*$/i'
  ```

- **`rule`**: A reusable `.rules:*` template combining `if` anchors and `changes` patterns, applied to jobs via `extends`:

  ```yaml
  .rules:patterns:clang_tidy:
    rules:
      - <<: *if-protected-check
      - <<: *if-dev-push
        changes: *patterns-c-files
  ```

  ```yaml
  clang_tidy_check:
    extends:
      - .rules:patterns:clang_tidy
  ```

### Adding a New Job, Rule, or `if` Anchor

1. **Adding a job**: Reuse an existing `.rules:*` template in the job's `extends` if one fits.
2. **Adding a rule**:
   - If the rule is driven by labels or patterns, add it via `.gitlab/ci/dependencies/dependencies.yml` and regenerate `rules.yml` (see [dependencies/README.md](./dependencies/README.md)).
   - Otherwise, add a `.rules:*` template in the manual section of `rules.yml` (above `# Auto Generated`). See [GitLab CI `rules:if` documentation](https://docs.gitlab.com/ee/ci/yaml/#rulesif).
3. **Adding an `if` anchor**: Add an anchor following the naming conventions below, for example:

   ```yaml
   .if-schedule: &if-schedule
     if: '$CI_PIPELINE_SOURCE == "schedule"'
   ```

### Naming Conventions

- **Common**: Use `_` within a multi-word phrase (e.g., `host_test`), and `-` between phrases (e.g., `protected-branch-push`).
- **`if` anchors**:
  - Label: `.if-label-<label_name>`
  - Branch / ref / tag: `.if-branch-<name>`, `.if-ref-<name>`, `.if-tag-<name>`
  - Common anchors: `protected-check` (`master`, `release/v*`, release tags, `qa-test*`), `dev-push` (non-protected push or MR pipeline), `revert-branch` (`revert-*` MR source branch)
- **`rules` templates**:
  - `.rules:build:<build_type>`
  - `.rules:test:<test_type>`
  - `.rules:labels:<label_1>-<label_2>`
  - `.rules:patterns:<patterns>`
  - `.rules:tag:<tag_name>`

## Manifest File (`.build-test-rules.yml`)

`.build-test-rules.yml` controls whether CI builds and tests each app. The Supported Targets table in an app's `README.md` is auto-generated by `pre-commit` from its `.build-test-rules.yml`.

For manifest syntax and options, refer to the [idf-build-apps Manifest Documentation](https://docs.espressif.com/projects/idf-build-apps/en/latest/manifest.html).

### Bypassing Dependency-Based Selection

Changed-file dependency filtering is disabled when any of the following is true:

- MR has the `BUILD_AND_TEST_ALL_APPS` label
- Pipeline variable `IDF_CI_SELECT_ALL_PYTEST_CASES=1` is set
- Pipeline runs on a protected branch

## Reusable Shell Script `tools/ci/utils.sh`

`tools/ci/utils.sh` contains shared shell helper functions available in CI scripts. To use them locally, add `source tools/ci/utils.sh` at the top of your script.

- **CI job helpers**: `add_gitlab_ssh_keys`, `add_github_ssh_keys`, `add_doc_server_ssh_keys`, `fetch_submodules`, `get_all_submodules`
- **Logging & execution**: `error`, `warning`, `info`, `run_cmd`, `retry_failed`

## Build System v2 Nightly Pipeline

The `buildv2` label runs the full Build System v2 pipeline. It runs the buildv2 child pipeline,
the build-system suite on Linux and Windows, and the QEMU and Linux-target test jobs.

A scheduled pipeline with the `SCHEDULED_BUILDV2` variable set to `true` runs the buildv2 child
pipeline without target tests. Apps that fail to build under Build System v2 are found without
using any hardware. On such a pipeline, `generate_build_child_pipeline` sets
`gitlab.test_enabled_toolchains` to an empty list for the buildv2 discovery. The buildv2 child
pipeline then has no `generate_test_child_pipeline` job.

To enable the buildv2 child pipeline on a schedule, set `SCHEDULED_BUILDV2` to `true` in the
variables of the schedule. To switch the buildv2 child pipeline off, remove the variable or set it
to `false`.

A Build System v2 build failure fails the scheduled pipeline.

## Revision Marker Naming Rules

When specifying chip revisions for test markers, configurations, or filenames, use `esp32<series>_rev<number>` (or `<series>_rev<number>` when brief):

> e.g., `esp32_rev3`, `esp32c2_rev2`, `esp32c3_rev1`, `esp32p4_rev1`, `esp32c5_rev1`

This convention replaces the legacy `eco` format (e.g., `esp32c2eco4`).
