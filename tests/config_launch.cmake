# Проверка переносимого запуска без сети, токенов и реальных пользовательских данных.
# Автор: Мизикин Владислав. Дата: 29.11.2026.
cmake_minimum_required(VERSION 3.24)
if(NOT DEFINED BOT OR NOT EXISTS "${BOT}")
    message(FATAL_ERROR "Не найден исполняемый файл jk_bot.")
endif()
string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef suffix)
set(root "${CMAKE_CURRENT_BINARY_DIR}/launch test ${suffix}")
set(local "${root}/local/JK_Assorty_Bot/TestCpp")
set(home "${root}/home")
set(work "${root}/work")
file(MAKE_DIRECTORY "${local}" "${home}" "${work}")

# Подменяем системные каталоги только для дочернего процесса; реальный токен исключён.
function(expect_error expected xdg home_dir localappdata)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env --unset=TELEGRAM_BOT_TOKEN
                "LOCALAPPDATA=${localappdata}" "XDG_CONFIG_HOME=${xdg}" "HOME=${home_dir}"
                "${BOT}" ${ARGN}
        WORKING_DIRECTORY "${work}"
        RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err
        ENCODING UTF-8 TIMEOUT 10)
    if(NOT "${result}" STREQUAL "1" OR NOT "${err}" MATCHES "${expected}")
        message(FATAL_ERROR "Ожидалось: ${expected}; код: ${result}; stdout: ${out}; stderr: ${err}")
    endif()
endfunction()

set(valid [=[{"group_id":0,"owner_id":0,"houses":{"1":"Дом 1"},"data_dir":"data_cpp"}]=])
set(native_true [=[{"group_id":0,"owner_id":0,"houses":{"1":"Дом 1"},"data_dir":"data_cpp","native_ca":true}]=])
set(native_invalid [=[{"group_id":0,"owner_id":0,"houses":{"1":"Дом 1"},"native_ca":"true"}]=])
set(backup "${root}/backup.sqlite3")

# Отсутствующий локальный файл не заменяется файлом из текущего каталога.
file(WRITE "${work}/config.json" "${valid}")
expect_error("Локальный config.json отсутствует" "${root}/local" "${home}" "${root}/local"
             --local-config --backup "${backup}")

# Действующий формат конфигурации не требует изменения, база привязана к выбранному файлу.
file(WRITE "${local}/config.json" "${valid}")
expect_error("База ещё не создана" "${root}/local" "${home}" "${root}/local"
             --local-config --backup "${backup}")
if(NOT EXISTS "${local}/data_cpp/instance_cpp.lock" OR EXISTS "${work}/data_cpp")
    message(FATAL_ERROR "Неверный каталог данных локального запуска.")
endif()
expect_error("TELEGRAM_BOT_TOKEN" "${root}/local" "${home}" "${root}/local"
             --local-config --check)

# Наличие локальной настройки TLS не делает резервное копирование сетевой операцией.
file(WRITE "${local}/config.json" "${native_true}")
expect_error("База ещё не создана" "${root}/local" "${home}" "${root}/local"
             --local-config --backup "${backup}")
file(WRITE "${local}/config.json" "${native_invalid}")
expect_error("native_ca должен иметь логический тип" "${root}/local" "${home}" "${root}/local"
             --local-config --check)

# Дополнительные функции включаются только явным логическим параметром.
foreach(flag IN ITEMS true false)
    string(JSON cfg SET "${valid}" neighbor_features_test_only "${flag}")
    file(WRITE "${local}/config.json" "${cfg}")
    expect_error("TELEGRAM_BOT_TOKEN" "${root}/local" "${home}" "${root}/local" --local-config --check)
endforeach()
foreach(flag IN ITEMS [=["true"]=] 1 null)
    string(JSON cfg SET "${valid}" neighbor_features_test_only "${flag}")
    file(WRITE "${local}/config.json" "${cfg}")
    expect_error("neighbor_features_test_only" "${root}/local" "${home}" "${root}/local" --local-config --check)
endforeach()

# Обязательный прокси проверяется до чтения токена, а резервная копия остаётся автономной.
file(WRITE "${local}/config.json" "${valid}")
expect_error("--require-socks5: задайте socks5_proxy" "${root}/local" "${home}" "${root}/local"
             --local-config --require-socks5 --check)
expect_error("База ещё не создана" "${root}/local" "${home}" "${root}/local"
             --local-config --require-socks5 --backup "${backup}")
foreach(proxy IN ITEMS [=[null]=] [=[true]=] [=[123]=] [=["http://127.0.0.1:1080"]=]
        [=["socks5://127.0.0.1:1080"]=] [=["socks5h://127.0.0.1:0"]=]
        [=["socks5h://127.0.0.1:65536"]=] [=["socks5h://user:secret@localhost:1080"]=]
        [=["socks5h://localhost:1080/path"]=] [=["socks5h://other/socket/proxy.sock"]=]
        [=["socks5h://localhost/"]=] [=["socks5h://localhost/socket/../proxy.sock"]=]
        [=["socks5h://localhost/socket/./proxy.sock"]=] [=["socks5h://localhost//proxy.sock"]=]
        [=["socks5h://localhost/socket/proxy.sock?x=1"]=] [=["socks5h://localhost/socket/%2e%2e/proxy.sock"]=])
    string(JSON cfg SET "${valid}" socks5_proxy "${proxy}")
    file(WRITE "${local}/config.json" "${cfg}")
    expect_error("socks5_proxy" "${root}/local" "${home}" "${root}/local"
                 --local-config --require-socks5 --check)
endforeach()
string(JSON cfg SET "${valid}" socks5_proxy [=["socks5h://127.0.0.1:1080"]=])
file(WRITE "${local}/config.json" "${cfg}")
expect_error("TELEGRAM_BOT_TOKEN" "${root}/local" "${home}" "${root}/local"
             --local-config --require-socks5 --check)
string(JSON cfg SET "${valid}" socks5_proxy [=[""]=])
file(WRITE "${local}/config.json" "${cfg}")
expect_error("--require-socks5: задайте socks5_proxy" "${root}/local" "${home}" "${root}/local"
             --local-config --require-socks5 --check)

string(REPEAT "a" 107 too_long)
string(JSON cfg SET "${valid}" socks5_proxy "\"socks5h://localhost/${too_long}\"")
file(WRITE "${local}/config.json" "${cfg}")
expect_error("socks5_proxy" "${root}/local" "${home}" "${root}/local" --local-config --check)
string(JSON cfg SET "${valid}" socks5_proxy [=["socks5h://localhost/socket/socks5.sock"]=])
file(WRITE "${local}/config.json" "${cfg}")
expect_error("TELEGRAM_BOT_TOKEN" "${root}/local" "${home}" "${root}/local" --local-config --require-socks5 --check)

# Секрет прокси читается отдельно, не выводится и не требуется для резервирования.
string(JSON cfg SET "${valid}" socks5_proxy [=["socks5h://127.0.0.1:1080"]=])
file(WRITE "${local}/config.json" "${cfg}")
foreach(auth IN ITEMS "" "user\n" "user\n\n" "user\npass\nthird\n" "user\nwrong password\n")
    file(WRITE "${local}/socks5.auth" "${auth}")
    expect_error("socks5.auth" "${root}/local" "${home}" "${root}/local"
                 --local-config --require-socks5 --check)
endforeach()
# Явно задаём окончания строк: запись в текстовом режиме на Windows
# может повторно преобразовать уже сформированную последовательность CRLF.
foreach(line_ending IN ITEMS LF CRLF)
    if(line_ending STREQUAL "LF")
        set(eol "\n")
    else()
        set(eol "\r\n")
    endif()
    file(CONFIGURE OUTPUT "${local}/socks5.auth" CONTENT "proxy-test\nsecret-test\n"
         @ONLY NEWLINE_STYLE ${line_ending})
    # Проверяем именно записанные байты, чтобы отказ генератора не выдавать за отказ бота.
    string(HEX "proxy-test${eol}secret-test${eol}" expected_hex)
    file(READ "${local}/socks5.auth" actual_hex HEX)
    if(NOT actual_hex STREQUAL expected_hex)
        message(FATAL_ERROR "Не удалось сформировать тестовый socks5.auth с окончаниями ${line_ending}.")
    endif()
    expect_error("TELEGRAM_BOT_TOKEN" "${root}/local" "${home}" "${root}/local"
                 --local-config --require-socks5 --check)
endforeach()
file(WRITE "${local}/config.json" "${valid}")
expect_error("socks5.auth" "${root}/local" "${home}" "${root}/local" --local-config --check)
expect_error("База ещё не создана" "${root}/local" "${home}" "${root}/local"
             --local-config --backup "${backup}")
file(REMOVE "${local}/socks5.auth")

# Прежний способ запуска и относительный config.json остаются доступными.
expect_error("База ещё не создана" "${root}/local" "${home}" "${root}/local"
             --config "${work}/config.json" --backup "${backup}")
expect_error("База ещё не создана" "${root}/local" "${home}" "${root}/local"
             --backup "${backup}")
expect_error("Неизвестный аргумент" "${root}/local" "${home}" "${root}/local"
             --local-config --config "${work}/config.json" --backup "${backup}")
expect_error("Не определён абсолютный локальный каталог" "relative" "relative" "relative"
             --local-config --backup "${backup}")
if(NOT WIN32)
    # На Linux используем HOME/.config, если XDG_CONFIG_HOME не задан абсолютным путём.
    set(fallback "${home}/.config/JK_Assorty_Bot/TestCpp")
    file(MAKE_DIRECTORY "${fallback}")
    file(WRITE "${fallback}/config.json" "${valid}")
    expect_error("База ещё не создана" "relative" "${home}" "relative"
                 --local-config --backup "${backup}")
    if(NOT EXISTS "${fallback}/data_cpp/instance_cpp.lock")
        message(FATAL_ERROR "Не сработал резервный путь HOME/.config.")
    endif()
endif()
file(REMOVE_RECURSE "${root}")
message(STATUS "Проверки локального запуска и совместимости конфигурации пройдены.")
