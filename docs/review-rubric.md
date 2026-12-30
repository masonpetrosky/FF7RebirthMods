# Engineering review rubric v1

Review the entire named revision in a fresh context. Give the reviewer this rubric and the commit ID.
Withhold prior reviews, target scores and proposed fixes until the assessment is complete.
Record the reviewer model, effort, commit and checks performed. A second reviewer should be able
to locate each material finding in that revision.

## Repository organization

| Component | Questions |
|---|---|
| Module boundaries | Are responsibilities and shared interfaces clear? Can a mod or pass change without unrelated edits? |
| Navigation and documentation | Can a new contributor find owners, setup, recovery and current state? Do links and commands work? |
| Build and packaging | Do standalone and combined builds agree on dependencies and shipped parts? Can maintainers verify which binaries shipped? |
| Test discoverability | Can contributors find the right tests, required fixtures and expected results for each subsystem from a clean checkout? |

## Code quality

| Component | Questions |
|---|---|
| Correctness and recovery | Do success, invalid input, interruption, concurrency and retry preserve user data and system invariants? |
| Maintainability | Are algorithms, interfaces and ownership readable, appropriately scoped and free of avoidable duplication? |
| Verification | Do independent assertions exercise real behavior, failures and regressions? What coverage gaps or stale baselines remain? |
| Performance and lifecycle design | Are critical paths bounded and allocations, workers, resources and histories managed across startup, replacement and teardown? |

## Scoring

Give each component a whole number from 1 to 10. The overall score for each table is the arithmetic
mean of its four scores, with no additional adjustment. Keep quarter points. Report both tables.
Assess a defect in the component it affects most. Use it in a second component only for a distinct impact.

| Score | Evidence |
|---|---|
| 10 | Exemplary throughout the examined scope, with repeatable evidence and no material gap found. |
| 9 | Strong across representative subsystems and failure paths. Remaining weaknesses are minor and localized. |
| 8 | Reliable in normal use with concrete, bounded gaps that merit work. |
| 7 | Useful safeguards or structure, with a material unresolved risk or repeated friction. |
| 6 | Several significant weaknesses require routine manual intervention. |
| 5 | Common changes or failure paths are unreliable despite some working practices. |
| 4 | Important workflows repeatedly break or lack clear ownership. |
| 3 | Basic workflows require extensive reconstruction or recovery. |
| 2 | Only isolated parts can be understood, built or used safely. |
| 1 | No workable evidence of the assessed capability. |

Inspect representative native, shader and Python code, automation, documentation, build definitions and tests.
For every score, cite evidence and the main limitation. Prioritize findings by consequence and likelihood.
Distinguish reproduced failures, source-based risks, missing inputs and untested assumptions. Do not claim a
runtime or image result from source review. If evidence is insufficient, mark the component unassessed and
omit its overall mean. Explain any rubric change and start a new comparison series when criteria change.
