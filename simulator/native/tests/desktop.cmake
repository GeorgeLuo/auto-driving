cmake_minimum_required(VERSION 3.24)

if(NOT IS_ABSOLUTE "${app}" OR NOT EXISTS "${app}")
  message(FATAL_ERROR "Pass the absolute Chase Lab executable path with -Dapp=...")
endif()

string(RANDOM LENGTH 16 nonce)
set(work "${CMAKE_CURRENT_BINARY_DIR}/Chase Lab smoke ${nonce}")
if(EXISTS "${work}" OR IS_SYMLINK "${work}")
  message(FATAL_ERROR "Test directory already exists: ${work}")
endif()
file(MAKE_DIRECTORY "${work}")

function(run seconds)
  message(STATUS "Chase Lab ${ARGV1}")
  execute_process(COMMAND "${app}" ${ARGN} WORKING_DIRECTORY "${work}" TIMEOUT ${seconds}
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE diagnostics)
  if(diagnostics)
    message("${diagnostics}")
  endif()
  if(NOT status STREQUAL "0")
    get_filename_component(bin "${app}" DIRECTORY)
    file(GLOB libraries RELATIVE "${bin}/../Frameworks" "${bin}/../Frameworks/*.dylib")
    string(REGEX MATCHALL "(Smoke |Chase Lab: )[^\n]+" checkpoints "${diagnostics}")
    string(SUBSTRING "${output}" 0 400 partial)
    message(FATAL_ERROR "Chase Lab ${ARGV1} failed (${status}) with libraries [${libraries}] "
      "after [${checkpoints}] ${partial}")
  endif()
  set(report "${output}" PARENT_SCOPE)
endfunction()

function(expect field expected)
  string(JSON actual ERROR_VARIABLE error GET "${report}" "${field}")
  if(error)
    message(FATAL_ERROR "Cannot read ${field} from command output: ${error}")
  elseif(NOT actual STREQUAL expected)
    message(FATAL_ERROR "Expected ${field} = ${expected}, got ${actual}")
  endif()
endfunction()

function(jpeg path result)
  file(READ "${path}" bytes HEX)
  # The episode and QQVGA render both use baseline JPEG at 160 x 120.
  # SOF0 gives eight-bit precision, height 0x78 and width 0xa0.
  if(NOT bytes MATCHES "^ffd8" OR NOT bytes MATCHES "ffc0001108007800a003" OR NOT bytes MATCHES "ffd9$")
    message(FATAL_ERROR "Expected a 160 x 120 color JPEG in ${path}")
  endif()
  set(${result} "${bytes}" PARENT_SCOPE)
endfunction()

run(10 --help)
if(NOT report MATCHES "--smoke-test")
  message(FATAL_ERROR "Missing desktop smoke option in help: ${report}")
endif()
run(45 --smoke-test --runs-dir "${work}")
if(NOT report MATCHES "Chase Lab smoke passed")
  message(FATAL_ERROR "Missing desktop shutdown confirmation")
endif()
file(GLOB tapes LIST_DIRECTORIES false "${work}/drive-*.json")
list(LENGTH tapes count)
if(NOT count EQUAL 1)
  message(FATAL_ERROR "Expected one saved drive in ${work}, found ${count}")
endif()

# The map from the editor is an ordinary scenario for the other commands.
run(20 native-sim-check "${work}/maps/room.json")
if(NOT report MATCHES "^ok +room\n")
  message(FATAL_ERROR "The edited map does not pass the check: ${report}")
endif()
run(10 native-sim-map show "${work}/maps/room.json")
string(JSON name GET "${report}" objects 4 id)
string(JSON fits GET "${report}" start fits)
if(NOT name STREQUAL "box" OR NOT fits)
  message(FATAL_ERROR "The edited map lost its box: ${report}")
endif()

# The composited frame and the exact drive prefix are paired in a report.
file(GLOB feedback "${work}/feedback-*")
list(LENGTH feedback count)
if(NOT count EQUAL 1)
  message(FATAL_ERROR "Expected a single feedback export")
endif()
run(10 --verify-feedback "${feedback}")
expect(kind feedback)
expect(marks 2)
expect(pixelsVerified ON)
expect(samplesVerified 30)
string(JSON verified GET "${report}" state verified)
string(JSON camera GET "${report}" view camera)
string(JSON image GET "${report}" view image frame)
if(NOT verified OR NOT camera STREQUAL "FOLLOW" OR NOT image EQUAL 30)
  message(FATAL_ERROR "Feedback did not capture the verified drive and camera at step 30")
endif()
file(READ "${feedback}/report.json" document)
string(JSON text GET "${document}" annotations items 1 text)
string(JSON base GET "${document}" capture viewRgbFnv32)
string(JSON annotated GET "${document}" capture annotatedRgbFnv32)
if(NOT text STREQUAL "200 ms before motion" OR base STREQUAL annotated)
  message(FATAL_ERROR "Feedback label or overlay is missing")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${tapes}" "${feedback}/tape.json"
  RESULT_VARIABLE mismatch)
if(mismatch)
  message(FATAL_ERROR "Feedback changed the original tape")
endif()

# Retain only the two synthetic screenshots with the packaged app when
# requested by the normal macOS build. No user recordings are involved.
if(DEFINED screenshots)
  if(NOT IS_ABSOLUTE "${screenshots}" OR EXISTS "${screenshots}" OR IS_SYMLINK "${screenshots}")
    message(FATAL_ERROR "Provide a new absolute screenshots directory")
  endif()
  file(MAKE_DIRECTORY "${screenshots}")
  foreach(name view annotated)
    file(COPY_FILE "${feedback}/${name}.png" "${screenshots}/${name}.png")
  endforeach()
endif()

# Both images are valid PNGs. A swapped composition must fail verification.
file(COPY_FILE "${feedback}/view.png" "${feedback}/annotated.png")
execute_process(COMMAND "${app}" --verify-feedback "${feedback}"
  WORKING_DIRECTORY "${work}" TIMEOUT 10
  RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE diagnostics)
if(NOT status STREQUAL "1" OR NOT diagnostics MATCHES "Feedback image mismatch")
  message(FATAL_ERROR "Unmatched feedback images returned ${status} with ${diagnostics}")
endif()

# An invalid output directory must fail the smoke command without changing
# the existing tape. Verify that tape immediately afterwards.
execute_process(COMMAND "${app}" --smoke-test --runs-dir "${tapes}"
  WORKING_DIRECTORY "${work}" TIMEOUT 45
  RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE diagnostics)
if(NOT status STREQUAL "1" OR NOT diagnostics MATCHES "Save failed" OR output MATCHES "smoke passed")
  message(FATAL_ERROR "Bad output directory returned ${status} with ${output} ${diagnostics}")
endif()

run(10 native-sim-replay "${tapes}" --object-motion false)
expect(verified ON)
expect(steps 30)
run(10 native-sim-trial export "${tapes}" episode --steps 30 --stride 3 --width 160 --height 120)
expect(verified ON)
expect(kind player)
expect(steps 30)
expect(stride 3)
jpeg("${work}/episode/images/000018.jpg" cut)

run(10 native-sim-trial fork episode fork --cut 18 --steps 3)
expect(verified ON)
expect(kind fork)
expect(cut 18)
expect(steps 3)
expect(movingAtCut ON)
foreach(branch a b)
  jpeg("${work}/fork/${branch}/images/000018.jpg" first)
  if(NOT first STREQUAL cut)
    message(FATAL_ERROR "Branch ${branch} did not start with the exported cut image")
  endif()
endforeach()

run(10 native-sim-ghost --help)
if(NOT report MATCHES "native-sim-ghost compare")
  message(FATAL_ERROR "Missing ghost comparison command in help: ${report}")
endif()
# A final flag must never be interpreted as a destination directory.
foreach(flag --receipts --camera-rendering)
  execute_process(COMMAND "${app}" native-sim-ghost compare unused unused "${flag}"
    WORKING_DIRECTORY "${work}" TIMEOUT 10 RESULT_VARIABLE status ERROR_VARIABLE diagnostics)
  if(NOT status STREQUAL "2" OR EXISTS "${work}/${flag}")
    message(FATAL_ERROR "Missing ghost output path returned ${status} with ${diagnostics}")
  endif()
endforeach()

run(10 automa-native-sim --camera-mode qqvga --render frame.jpg)
jpeg("${work}/frame.jpg" frame)
run(10 automa-native-sim --camera-mode qqvga --camera-rendering picar --render photo.jpg)
jpeg("${work}/photo.jpg" photo)
if(photo STREQUAL frame)
  message(FATAL_ERROR "PiCar rendering left the standard camera image unchanged")
endif()
run(10 automa-native-sim --camera-mode qqvga --camera-rendering picar-v1 --render original.jpg)
jpeg("${work}/original.jpg" original)
if(original STREQUAL frame OR original STREQUAL photo)
  message(FATAL_ERROR "Original PiCar surfaces not selected")
endif()
run(10 automa-native-sim --camera-mode qqvga --camera-rendering standard --render restored.jpg)
jpeg("${work}/restored.jpg" restored)
if(NOT restored STREQUAL frame)
  message(FATAL_ERROR "Explicit and default standard cameras differ")
endif()

# Drive the packaged simulator in lockstep with a map from outside the app.
# The stream holds raw pixels, so send it to a file.
file(READ "${tapes}" document)
string(JSON scene GET "${document}" configuration)
file(WRITE "${work}/scene.json" "${scene}")
file(WRITE "${work}/requests" "{\"type\":\"observe\"}\n"
  "{\"type\":\"act\",\"frameIndex\":0,\"steps\":16,\"motion\":\"forward\",\"steering\":0.2,\"throttle\":1}\n"
  "{\"type\":\"observe\"}\n{\"type\":\"close\"}\n")
execute_process(COMMAND "${app}" native-sim-lockstep scene.json --width 160 --height 120 --tape lockstep.json
  WORKING_DIRECTORY "${work}" TIMEOUT 10 INPUT_FILE "${work}/requests" OUTPUT_FILE "${work}/replies"
  RESULT_VARIABLE status ERROR_VARIABLE diagnostics)
file(SIZE "${work}/replies" bytes)
# Two RGB images and five short headers.
if(NOT status STREQUAL "0" OR bytes LESS 115200 OR bytes GREATER 116200)
  message(FATAL_ERROR "Lockstep drive returned ${status} and ${bytes} bytes with ${diagnostics}")
endif()
run(10 native-sim-replay lockstep.json)
expect(verified ON)
expect(steps 16)
expect(controller lockstep)
expect(exposures 2)
run(10 native-sim-trial export lockstep.json agent-episode --stride 16)
expect(kind lockstep)
expect(controller lockstep)
expect(width 160)
expect(height 120)
jpeg("${work}/agent-episode/images/000000.jpg" start)

# Check that map beside a broken one, in two lights.
file(WRITE "${work}/broken.json" "{\"scenarioId\": ")
file(WRITE "${work}/plan.json" "{\"version\": 1, \"factors\": {\"light\": {\"bright\": {}, "
  "\"dim\": {\"patch\": {\"map\": {\"light\": {\"lux\": 15}}}}}}}")
execute_process(COMMAND "${app}" native-sim-check scene.json broken.json --plan plan.json --output checks
  --width 160 --height 120 --camera-rendering picar WORKING_DIRECTORY "${work}" TIMEOUT 20
  RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE diagnostics)
if(NOT status STREQUAL "1" OR NOT output MATCHES "scene,light=dim" OR NOT output MATCHES "all cases: broken.json")
  message(FATAL_ERROR "Mixed check returned ${status} with ${output} ${diagnostics}")
endif()
file(READ "${work}/checks/report.json" report)
expect(kind check)
string(JSON usable GET "${report}" maps scene ok)
string(JSON unusable GET "${report}" maps broken error)
jpeg("${work}/checks/images/scene,light=bright.jpg" bright)
jpeg("${work}/checks/images/scene,light=dim.jpg" dim)
if(NOT usable EQUAL 2 OR NOT unusable EQUAL 2 OR bright STREQUAL dim OR NOT EXISTS "${work}/checks/overview-1.jpg")
  message(FATAL_ERROR "Unexpected results for ${usable} usable and ${unusable} unusable cases")
endif()

# Compare two policies that gave the same commands, from tapes that were just made.
file(WRITE "${work}/requests" "{\"type\":\"observe\"}\n"
  "{\"type\":\"act\",\"frameIndex\":0,\"steps\":8,\"motion\":\"forward\",\"steering\":0.5,\"throttle\":1}\n"
  "{\"type\":\"observe\"}\n"
  "{\"type\":\"act\",\"frameIndex\":8,\"steps\":8,\"motion\":\"forward\",\"steering\":-0.5,\"throttle\":1}\n")
file(MAKE_DIRECTORY "${work}/comparison/tapes/scene")
# Identical opaque markers stand in for the client digests in this native
# smoke fixture. tests/compare.py also runs the real client against the app.
file(SHA256 "${work}/checks/report.json" check_digest)
string(SHA256 marker "same test observations")
set(runs "")
foreach(policy a b)
  set(tape "tapes/scene/${policy}-1.json")
  execute_process(COMMAND "${app}" native-sim-lockstep scene.json --width 80 --height 60 --tape "comparison/${tape}"
    WORKING_DIRECTORY "${work}" TIMEOUT 10 INPUT_FILE "${work}/requests" OUTPUT_FILE "${work}/replies" RESULT_VARIABLE status)
  if(NOT status STREQUAL "0")
    message(FATAL_ERROR "Cannot make a comparison tape")
  endif()
  file(READ "${work}/comparison/${tape}" document)
  string(JSON trace GET "${document}" evaluator trace32)
  list(APPEND runs "{\"case\": \"scene\", \"policy\": \"${policy}\", \"repeat\": 1, \"status\": \"complete\", \"decisions\": 2, \"tape\": \"${tape}\", \"trace32\": ${trace}, \"firstImageSha256\": \"${marker}\", \"digest\": \"${marker}\", \"log\": null}")
endforeach()
list(JOIN runs ", " runs)
file(WRITE "${work}/comparison/runs.json" "{\"schemaVersion\": 1, \"kind\": \"policy-runs\", \"classification\": \"non-sensor\", "
  "\"complete\": true, \"schedule\": {\"decisions\": 2, \"steps\": 8, \"delay\": 0, \"repeats\": 1}, "
  "\"policies\": [{\"name\": \"a\"}, {\"name\": \"b\"}], \"check\": {\"reportSha256\": \"${check_digest}\", \"cases\": 1, \"unusable\": [], "
  "\"selected\": [{\"id\": \"scene\", \"map\": \"scene\", \"levels\": {}, \"warnings\": [], "
  "\"image\": {\"width\":80,\"height\":60,\"quality\":0.8,\"rendering\":\"standard\"}}]}, \"runs\": [${runs}]}")
foreach(expected "Saved comparison/report.json" "It agrees with comparison/report.json")
  run(20 native-sim-compare comparison)
  if(NOT report MATCHES "${expected}" OR NOT report MATCHES "a and b gave the same commands in 1 case")
    message(FATAL_ERROR "Unexpected comparison: ${report}")
  endif()
endforeach()
file(READ "${work}/comparison/report.json" report)
expect(kind policy-comparison)
string(JSON evidence GET "${report}" cases 0 drives b 0 evidence)
if(NOT evidence STREQUAL "verified" OR NOT EXISTS "${work}/comparison/overview-1.jpg")
  message(FATAL_ERROR "The comparison has ${evidence} evidence or no overview")
endif()

# Look at both drives with the assets of the app and without a window. The
# markers above are no real digests, which the view has to notice.
file(GLOB_RECURSE before "${work}/comparison/*")
run(30 --inspect comparison --smoke-test --runs-dir "${work}/views")
expect(kind "comparison-smoke")
string(STRIP "${report}" document)
if(NOT document MATCHES "^[{][^\n]*[}]$")
  message(FATAL_ERROR "Expected only the comparison JSON on stdout")
endif()
string(REGEX MATCHALL "\"current\":true" pictures "${report}")
string(REGEX MATCHALL "\"startImageMatchesRecord\":false" doubts "${report}")
list(LENGTH pictures pictures)
list(LENGTH doubts doubts)
file(GLOB_RECURSE after "${work}/comparison/*")
if(NOT report MATCHES "\"case\":\"scene\"" OR NOT pictures EQUAL 2 OR NOT doubts EQUAL 2 OR NOT before STREQUAL after)
  message(FATAL_ERROR "Unexpected view of a comparison: ${report}")
endif()
file(GLOB views "${work}/views/feedback-*")
run(10 --verify-feedback "${views}")
string(JSON verified GET "${report}" state verified)
string(JSON steps GET "${report}" state right steps)
if(NOT verified OR NOT steps EQUAL 16 OR NOT EXISTS "${views}/left.json")
  message(FATAL_ERROR "Feedback on a comparison is not verified: ${report}")
endif()

file(REMOVE_RECURSE "${work}")
message(STATUS "Chase Lab smoke passed after shutdown, feedback, replay, export, fork, render, lockstep, check, compare and its view")
