#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
mkdir -p artifacts
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
	-Isrc src/usb_descriptors.c tests/test_descriptors.c -o artifacts/test-descriptors
artifacts/test-descriptors
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 -Isrc src/uvk1_cdc.c tests/test_uvk1_cdc.c -o artifacts/test-uvk1-cdc
artifacts/test-uvk1-cdc
cjson=.platformio/packages/framework-espidf/components/json/cJSON
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 -Itests/host -Isrc -I"$cjson" src/app_config.c src/network_settings.c "$cjson/cJSON.c" tests/test_config.c -lm -o artifacts/test-config
ASAN_OPTIONS=detect_leaks=0 artifacts/test-config
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 -Isrc -I"$cjson" src/network_settings.c "$cjson/cJSON.c" tests/test_network_settings.c -lm -o artifacts/test-network-settings
artifacts/test-network-settings
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 -Itests/host -Isrc -I"$cjson" src/network_address.c tests/test_network_address.c -o artifacts/test-network-address
artifacts/test-network-address
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 -Itests/host -Isrc -I"$cjson" src/usb_resources.c "$cjson/cJSON.c" tests/test_resources.c -lm -o artifacts/test-resources
artifacts/test-resources
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 -Isrc src/ble_pipe.c src/uvk1_cdc.c tests/test_ble_pipe.c -o artifacts/test-ble-pipe
artifacts/test-ble-pipe
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 -Isrc src/board_patterns.c tests/test_board_patterns.c -o artifacts/test-board-patterns
artifacts/test-board-patterns
cc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 -Itests/host -Isrc src/factory_reset.c tests/test_factory_reset.c -o artifacts/test-factory-reset
artifacts/test-factory-reset
cc -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -fsanitize=address,undefined -g \
 -Itests/host -Isrc -I"$cjson" src/app_jobs.c "$cjson/cJSON.c" tests/test_board_jobs.c -lm -o artifacts/test-board-jobs
artifacts/test-board-jobs
