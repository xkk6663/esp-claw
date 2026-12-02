# Re-apply fork fixes to managed LCD drivers after Component Manager restores them.
# These two packages still use the pre-IDF-6 RGB endian API and are not used by
# the Korvo-1 board, but they are pulled in as optional lua_module_lcd deps.
function(edge_agent_patch_legacy_lcd_drivers managed_root)
    foreach(pair
            "espressif__esp_lcd_gc9107|esp_lcd_gc9107.c"
            "espressif__esp_lcd_gc9d01|esp_lcd_gc9d01.c")
        string(REPLACE "|" ";" pair_list "${pair}")
        list(GET pair_list 0 component)
        list(GET pair_list 1 source_file)
        set(source_path "${managed_root}/${component}/${source_file}")
        if(NOT EXISTS "${source_path}")
            continue()
        endif()

        file(READ "${source_path}" content)
        if(content MATCHES "panel_dev_config->rgb_endian")
            string(REPLACE "panel_dev_config->rgb_endian"
                    "panel_dev_config->rgb_ele_order" content "${content}")
            string(REPLACE "LCD_RGB_ENDIAN_RGB"
                    "LCD_RGB_ELEMENT_ORDER_RGB" content "${content}")
            string(REPLACE "LCD_RGB_ENDIAN_BGR"
                    "LCD_RGB_ELEMENT_ORDER_BGR" content "${content}")
            file(WRITE "${source_path}" "${content}")
            message(STATUS "[edge_agent] patched legacy LCD driver ${component}")
        endif()
    endforeach()
endfunction()
