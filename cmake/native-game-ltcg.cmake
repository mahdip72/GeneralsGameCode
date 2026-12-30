# Only project-owned engine targets participate. Keep third-party archives,
# shader generators and development tools on their existing compile settings.
function(rts_enable_game_ltcg)
    set(archives
        core_renderer core_ww3d2_native core_task_runtime core_wwmath core_wwlib
        core_wwsaveload core_wwdebug core_debug core_profile_legacy
        core_compression core_network_io core_browserdispatchwin
        core_runtime_epoch_contract core_replay_command_contract
        rts_ffmpeg_movie_playback rts_ffmpeg_audio_decoder
        rts_native_audio_manager rts_native_audio_asset_source
        rts_xaudio2_pcm_voice rts_xaudio2_audio_service)
    set(products)
    foreach(title IN ITEMS g z)
        if(TARGET ${title}_generals)
            list(APPEND products ${title}_generals)
            list(APPEND archives ${title}_gameengine ${title}_gameenginedevice
                ${title}_ww3d2 ${title}_wwdownload)
        endif()
    endforeach()
    if(NOT products)
        message(FATAL_ERROR "LTCG needs at least one game executable")
    endif()

    # Propagate the link requirement to consumers of optimized archives,
    # including the launcher and the runtime regression executables.
    set(link_flags "$<$<CONFIG:Release>:/LTCG;/CGTHREADS:2;/INCREMENTAL:NO>")
    foreach(archive IN LISTS archives)
        if(TARGET ${archive})
            set_property(TARGET ${archive} APPEND PROPERTY STATIC_LIBRARY_OPTIONS
                "$<$<CONFIG:Release>:/LTCG>")
            target_link_options(${archive} INTERFACE "${link_flags}")
        endif()
    endforeach()
    foreach(product IN LISTS products)
        target_link_options(${product} PRIVATE "${link_flags}")
    endforeach()
    foreach(target IN LISTS products archives)
        if(TARGET ${target})
            target_compile_options(${target} PRIVATE
                "$<$<AND:$<CONFIG:Release>,$<COMPILE_LANGUAGE:C,CXX>>:/GL;/Ob3;/fp:precise>")
        endif()
    endforeach()
endfunction()
