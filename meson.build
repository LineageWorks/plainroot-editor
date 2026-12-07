project(
  'plainroot-editor',
  'cpp',
  version: '0.1.0',
  license: 'GPL-3.0-or-later',
  license_files: ['LICENSE'],
  meson_version: '>= 1.3.0',
  default_options: [
    'warning_level=3',
    'cpp_std=c++23',
    'default_library=shared',
  ],
)

toolkit_dep = dependency('plainroot-toolkit', version: '>= 0.25.0')
ui_dep = dependency('plainroot-ui', version: '>= 0.50.0')
core_dep = dependency('plainroot-core', version: '>= 0.7.0')
i18n_dep = dependency('plainroot-i18n', version: '>= 0.1.0')
image_dep = dependency('plainroot-image')
gio_dep = dependency('gio-2.0')
source_dep = dependency('plainroot-source', version: '>= 0.2.0')
markdown_dep = dependency('plainroot-ui-mdviewer', version: '>= 0.3.0')

subdir('po')

document_sources = files('src/document.cpp', 'src/document_io.cpp')
document_api = shared_library(
  'plainroot-editor-document',
  document_sources + files('src/document_api.cpp'),
  include_directories: include_directories('include'),
  dependencies: core_dep,
  gnu_symbol_visibility: 'hidden',
  soversion: '0',
  version: meson.project_version(),
  install: true,
)
install_headers('include/plainroot/editor/document.h', subdir: 'plainroot/editor')
import('pkgconfig').generate(
  document_api,
  name: 'plainroot-editor-document',
  description: 'Plainroot ordinary text document model',
  requires: core_dep,
)

editor_sources = [
  'src/main.cpp',
  'src/editor_initial_open.cpp',
  'src/draft_store.cpp',
  'src/session_store.cpp',
  'src/editor_ui.cpp',
  'src/editor_ui_adaptive.cpp',
  'src/editor_ui_welcome.cpp',
  'src/editor_ui_documents.cpp',
  'src/editor_ui_actions.cpp',
  'src/editor_ui_menu.cpp',
  'src/editor_ui_chooser.cpp',
  'src/editor_ui_folder.cpp',
  'src/editor_ui_files.cpp',
  'src/editor_ui_dirty.cpp',
  'src/editor_ui_drafts.cpp',
  'src/editor_ui_async.cpp',
  'src/editor_ui_session.cpp',
  'src/editor_ui_watch.cpp',
  'src/editor_ui_search.cpp',
  'src/editor_ui_content.cpp',
]
editor_dependencies = [toolkit_dep, ui_dep, core_dep, i18n_dep, image_dep, gio_dep, source_dep, markdown_dep]
editor_cpp_args = []

large_document_source_files = []
if get_option('build_large_document_prototype')
  add_languages('c', native: true)
  if not core_dep.version().version_compare('>=0.10.0')
    error('The large-document editor requires plainroot-core >= 0.10.0')
  endif
  if not ui_dep.version().version_compare('>=0.34.0')
    error('The large-document editor requires plainroot-ui >= 0.34.0')
  endif

  prototype_threads_dep = dependency('threads')
  large_document_icu_dep = dependency('icu-i18n', version: '>= 60.0')
  large_document_icu_uc_dep = dependency('icu-uc', version: '>= 60.0')
  large_document_render_dep = dependency(
    'plainroot-render',
    version: '>= 0.16.0',
  )
  virtual_pointer_wayland_dep = dependency('wayland-client', native: true)
  virtual_pointer_wayland_scanner = find_program('wayland-scanner')
  large_document_dependencies = [
    core_dep,
    large_document_render_dep,
    prototype_threads_dep,
    large_document_icu_dep,
    large_document_icu_uc_dep,
  ]
  virtual_pointer_protocol = files(
    'tests/protocols/wlr-virtual-pointer-unstable-v1.xml',
  )
  virtual_pointer_protocol_header = custom_target(
    'plainroot-editor-wlr-virtual-pointer-header',
    input: virtual_pointer_protocol,
    output: 'wlr-virtual-pointer-unstable-v1-client-protocol.h',
    command: [
      virtual_pointer_wayland_scanner,
      'client-header',
      '@INPUT@',
      '@OUTPUT@',
    ],
  )
  virtual_pointer_protocol_code = custom_target(
    'plainroot-editor-wlr-virtual-pointer-code',
    input: virtual_pointer_protocol,
    output: 'wlr-virtual-pointer-unstable-v1-protocol.c',
    command: [
      virtual_pointer_wayland_scanner,
      'private-code',
      '@INPUT@',
      '@OUTPUT@',
    ],
  )
  executable(
    'plainroot-editor-virtual-pointer',
    [
      'tests/virtual_pointer_client.cpp',
      'tests/virtual_pointer_session.cpp',
      'tests/virtual_pointer_session.hpp',
      virtual_pointer_protocol_header,
      virtual_pointer_protocol_code,
    ],
    dependencies: [virtual_pointer_wayland_dep],
    native: true,
    install: false,
  )
  large_document_paragraph_summary_test = executable(
    'plainroot-editor-large-document-paragraph-summary-test',
    [
      'src/large_document_paragraph_summary.cpp',
      'tests/large_document_paragraph_summary_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: [large_document_icu_dep, large_document_icu_uc_dep],
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test('large-document bounded paragraph summaries',
       large_document_paragraph_summary_test)
  large_document_source_files = [
    'src/large_document_grapheme.cpp',
    'src/large_document_paragraph_summary.cpp',
    'src/large_document_profile.cpp',
    'src/large_document_source_prototype.cpp',
    'src/large_document_source_edit.cpp',
    'src/large_document_source_memory.cpp',
    'src/large_document_source_index.cpp',
    'src/large_document_source_reindex.cpp',
    'src/large_document_source_oversized_edit.cpp',
    'src/large_document_source_indexed_oversized_edit.cpp',
    'src/large_document_source_partial_line_edit.cpp',
    'src/large_document_source_oversized_history.cpp',
    'src/large_document_source_oversized_split.cpp',
    'src/large_document_source_reindex_partial.cpp',
    'src/large_document_source_revert.cpp',
    'src/large_document_source_save.cpp',
    'src/large_document_source_stream.cpp',
    'src/large_document_source_cancel.cpp',
    'src/large_document_source_search.cpp',
    'src/large_document_source_replace_all.cpp',
    'src/large_document_source_bidi.cpp',
    'src/large_document_source_visual_index.cpp',
    'src/large_document_source_view.cpp',
    'src/large_document_source_window.cpp',
    'src/large_document_shaping_window.cpp',
    'src/large_document_piece_table_prototype.cpp',
    'src/large_document_piece_table_replace_all.cpp',
    'src/large_document_history_prototype.cpp',
  ]
  editor_sources += large_document_source_files + [
    'src/large_document_session_memory.cpp',
    'src/large_document_session_prototype.cpp',
    'src/large_document_session_selection.cpp',
    'src/large_document_session_selection_navigation.cpp',
    'src/large_document_session_search.cpp',
    'src/large_document_session_view.cpp',
    'src/large_document_session_window.cpp',
    'src/large_document_session_boundary.cpp',
    'src/editor_ui_large_document_profile.cpp',
    'src/editor_ui_large_document_presentation.cpp',
    'src/editor_ui_large_document_search_profile.cpp',
    'src/editor_ui_large_document_history_profile.cpp',
    'src/editor_ui_large_document_history_mixed.cpp',
    'src/editor_ui_large_document_pending_view_profile.cpp',
    'src/editor_ui_large_document_window_profile.cpp',
    'src/editor_ui_large_document_window_presentation.cpp',
    'src/editor_ui_large_document_line_seek_profile.cpp',
    'src/editor_ui_large_document_pointer_caret_profile.cpp',
    'src/editor_ui_large_document_pointer_drag_profile.cpp',
    'src/editor_ui_large_document_save_profile.cpp',
    'src/editor_ui_large_document_open.cpp',
    'src/editor_ui_large_document_clipboard.cpp',
    'src/editor_ui_large_document_input.cpp',
    'src/editor_ui_large_document.cpp',
    'src/editor_ui_large_document_dispatch.cpp',
    'src/editor_ui_large_document_seek.cpp',
  ]
  editor_dependencies += [prototype_threads_dep, large_document_icu_dep,
                          large_document_icu_uc_dep]
  editor_cpp_args += ['-DPLAINROOT_EDITOR_LARGE_DOCUMENTS_ENABLED=1']
endif

executable(
  'plainroot-editor',
  editor_sources + document_sources,
  include_directories: include_directories('src'),
  dependencies: editor_dependencies,
  cpp_args: editor_cpp_args,
  install: true,
)

open_path_queue_test = executable(
  'plainroot-editor-open-path-queue-test',
  'tests/open_path_queue_test.cpp',
  install: false,
  build_by_default: get_option('build_tests'),
)
test('open path queue append and replacement', open_path_queue_test)

document_save_test = executable(
  'plainroot-editor-document-save-test',
  [
    'tests/document_save_test.cpp',
    'src/document.cpp',
    'src/document_io.cpp',
  ],
  include_directories: include_directories('src'),
  dependencies: [core_dep],
  install: false,
  build_by_default: get_option('build_tests'),
)
test('document save overwrite confirmation contract', document_save_test)

document_mount_lease_probe = executable(
  'plainroot-editor-document-mount-lease-probe',
  [
    'tests/document_mount_lease_probe.cpp',
    'src/document.cpp',
    'src/document_io.cpp',
  ],
  include_directories: include_directories('src'),
  dependencies: [core_dep],
  install: false,
  build_by_default: get_option('build_tests'),
)

if get_option('build_large_document_prototype')
  executable(
    'plainroot-editor-large-document-probe',
    large_document_source_files + [
      'src/large_document_edit_demo.cpp',
      'src/large_document_benchmark.cpp',
      'src/large_document_search_benchmark.cpp',
      'src/large_document_save_benchmark.cpp',
      'src/large_document_probe.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
  )

  large_document_editable_source_test = executable(
    'plainroot-editor-large-document-editable-source-test',
    large_document_source_files + [
      'tests/large_document_editable_source_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document editable source contract',
    large_document_editable_source_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 30,
  )

  large_document_utf8_boundary_test = executable(
    'plainroot-editor-large-document-utf8-boundary-test',
    large_document_source_files + [
      'tests/large_document_utf8_boundary_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document UTF-8 scan-boundary and invalid-input handling',
    large_document_utf8_boundary_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 30,
  )

  large_document_source_bidi_test = executable(
    'plainroot-editor-large-document-source-bidi-test',
    large_document_source_files + [
      'tests/large_document_source_bidi_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document source-resolved mixed-script windows',
    large_document_source_bidi_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 300,
  )

  large_document_source_bidi_shaping_test = executable(
    'plainroot-editor-large-document-source-bidi-shaping-test',
    large_document_source_files + [
      'tests/large_document_source_bidi_shaping_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies + [ui_dep],
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document editor UI bidi windows match full layout',
    large_document_source_bidi_shaping_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 90,
  )

  large_document_combining_window_test = executable(
    'plainroot-editor-large-document-combining-window-test',
    large_document_source_files + [
      'tests/large_document_combining_window_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document bounded windows through continuous combining text',
    large_document_combining_window_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 60,
  )

  large_document_combining_shaping_test = executable(
    'plainroot-editor-large-document-combining-shaping-test',
    large_document_source_files + [
      'tests/large_document_combining_shaping_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies + [large_document_render_dep],
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document continuous combining Arabic matches full layout',
    large_document_combining_shaping_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 90,
  )

  large_document_oversized_line_test = executable(
    'plainroot-editor-large-document-oversized-line-test',
    large_document_source_files + [
      'tests/large_document_oversized_line_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document oversized-line metadata and byte preservation',
    large_document_oversized_line_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 60,
  )

  large_document_single_line_test = executable(
    'plainroot-editor-large-document-single-line-test',
    large_document_source_files + [
      'src/large_document_session_prototype.cpp',
      'src/large_document_session_selection.cpp',
      'src/large_document_session_selection_navigation.cpp',
      'src/large_document_session_memory.cpp',
      'src/large_document_session_search.cpp',
      'src/large_document_session_view.cpp',
      'tests/large_document_single_line_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document 256 MiB single-line edit, save, selection export, and cancellation',
    large_document_single_line_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 300,
  )

  large_document_many_lines_test = executable(
    'plainroot-editor-large-document-many-lines-test',
    large_document_source_files + [
      'tests/large_document_many_lines_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document 16 MiB with 400,000 short lines',
    large_document_many_lines_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 90,
  )

  large_document_many_lines_256m_test = executable(
    'plainroot-editor-large-document-many-lines-256m-test',
    large_document_source_files + [
      'tests/large_document_many_lines_256m_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document 256 MiB with 4,194,304 ordinary lines and exact save',
    large_document_many_lines_256m_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 300,
  )

  large_document_partial_index_test = executable(
    'plainroot-editor-large-document-partial-index-test',
    large_document_source_files + [
      'tests/large_document_partial_index_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document editing during background indexing',
    large_document_partial_index_test,
    args: [meson.current_build_dir()],
    # Hold the scanner briefly after an oversized boundary is indexed so the
    # regression can queue edits before it consumes the trailing rows.
    env: {
      'PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE': '1',
      'PLAINROOT_EDITOR_LARGE_DOCUMENT_PROFILE_PENDING_VIEW_EDIT': '1',
    },
    is_parallel: false,
    timeout: 90,
  )

  large_document_search_test = executable(
    'plainroot-editor-large-document-search-test',
    large_document_source_files + [
      'tests/large_document_source_search_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document bounded asynchronous search',
    large_document_search_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 30,
  )

  large_document_replace_all_test = executable(
    'plainroot-editor-large-document-replace-all-test',
    large_document_source_files + [
      'src/large_document_session_prototype.cpp',
      'src/large_document_session_selection.cpp',
      'src/large_document_session_selection_navigation.cpp',
      'src/large_document_session_memory.cpp',
      'src/large_document_session_search.cpp',
      'src/large_document_session_view.cpp',
      'tests/large_document_replace_all_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document bounded atomic Replace All with undo and redo',
    large_document_replace_all_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 60,
  )

  large_document_session_test = executable(
    'plainroot-editor-large-document-session-test',
    large_document_source_files + [
      'src/large_document_session_prototype.cpp',
      'src/large_document_session_selection.cpp',
      'src/large_document_session_selection_navigation.cpp',
      'src/large_document_session_memory.cpp',
      'src/large_document_session_search.cpp',
      'src/large_document_session_view.cpp',
      'tests/large_document_session_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document bounded editor viewport and source mapping',
    large_document_session_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 30,
  )

  large_document_burst_test = executable(
    'plainroot-editor-large-document-burst-test',
    large_document_source_files + [
      'src/large_document_session_prototype.cpp',
      'src/large_document_session_memory.cpp',
      'src/large_document_session_search.cpp',
      'src/large_document_session_view.cpp',
      'tests/large_document_session_burst_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document coalesced burst editing',
    large_document_burst_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 30,
  )

  large_document_line_window_test = executable(
    'plainroot-editor-large-document-line-window-test',
    large_document_source_files + [
      'src/large_document_session_prototype.cpp',
      'src/large_document_session_selection.cpp',
      'src/large_document_session_memory.cpp',
      'src/large_document_session_search.cpp',
      'src/large_document_session_view.cpp',
      'src/large_document_session_window.cpp',
      'src/large_document_session_boundary.cpp',
      'tests/large_document_line_window_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document editable bounded long-line windows',
    large_document_line_window_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 45,
  )

  large_document_line_seek_test = executable(
    'plainroot-editor-large-document-line-seek-test',
    large_document_source_files + [
      'src/large_document_session_prototype.cpp',
      'src/large_document_session_selection.cpp',
      'src/large_document_session_memory.cpp',
      'src/large_document_session_search.cpp',
      'src/large_document_session_view.cpp',
      'src/large_document_session_window.cpp',
      'src/large_document_session_boundary.cpp',
      'tests/large_document_line_seek_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document grapheme-safe pointer seeking in long lines',
    large_document_line_seek_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 45,
  )

  large_document_bidi_window_navigation_test = executable(
    'plainroot-editor-large-document-bidi-window-navigation-test',
    large_document_source_files + [
      'src/large_document_session_prototype.cpp',
      'src/large_document_session_selection.cpp',
      'src/large_document_session_memory.cpp',
      'src/large_document_session_search.cpp',
      'src/large_document_session_view.cpp',
      'src/large_document_session_window.cpp',
      'src/large_document_session_boundary.cpp',
      'tests/large_document_bidi_window_navigation_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document bidi-aware horizontal window boundaries',
    large_document_bidi_window_navigation_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 45,
  )

  large_document_bidi_context_test = executable(
    'plainroot-editor-large-document-bidi-context-test',
    large_document_source_files + [
      'tests/large_document_bidi_context_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies + [large_document_render_dep],
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document weak-bidi context around viewport boundary',
    large_document_bidi_context_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 30,
  )

  large_document_early_line_window_test = executable(
    'plainroot-editor-large-document-early-line-window-test',
    large_document_source_files + [
      'src/large_document_session_prototype.cpp',
      'src/large_document_session_memory.cpp',
      'src/large_document_session_search.cpp',
      'src/large_document_session_view.cpp',
      'src/large_document_session_window.cpp',
      'src/large_document_session_boundary.cpp',
      'tests/large_document_early_line_window_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document early editable window during line indexing',
    large_document_early_line_window_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 180,
  )

  large_document_save_race_test = executable(
    'plainroot-editor-large-document-save-race-test',
    large_document_source_files + [
      'tests/large_document_save_race_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: large_document_dependencies,
    install: false,
    build_by_default: get_option('build_tests'),
  )
  test(
    'large-document save detects target replacement during streaming',
    large_document_save_race_test,
    args: [meson.current_build_dir()],
    is_parallel: false,
    timeout: 60,
  )
endif

install_data(
  'data/org.plainroot.Editor.desktop',
  install_dir: get_option('datadir') / 'applications',
)
