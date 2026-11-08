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

toolkit_dep = dependency('plainroot-toolkit', version: '>= 0.21.0')
ui_dep = dependency('plainroot-ui', version: '>= 0.26.0')
core_dep = dependency('plainroot-core', version: '>= 0.7.0')
i18n_dep = dependency('plainroot-i18n', version: '>= 0.1.0')

subdir('po')

executable(
  'plainroot-editor',
  [
    'src/main.cpp',
    'src/document.cpp',
    'src/document_io.cpp',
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
  ],
  include_directories: include_directories('src'),
  dependencies: [toolkit_dep, ui_dep, core_dep, i18n_dep],
  install: true,
)

open_path_queue_test = executable(
  'plainroot-editor-open-path-queue-test',
  'tests/open_path_queue_test.cpp',
  install: false,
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
)

if get_option('build_large_document_prototype')
  if not core_dep.version().version_compare('>=0.9.0')
    error('The large-document save prototype requires plainroot-core >= 0.9.0')
  endif

  prototype_threads_dep = dependency('threads')
  large_document_source_files = [
    'src/large_document_source_prototype.cpp',
    'src/large_document_source_index.cpp',
    'src/large_document_source_reindex.cpp',
    'src/large_document_source_reindex_partial.cpp',
    'src/large_document_source_save.cpp',
    'src/large_document_source_view.cpp',
    'src/large_document_piece_table_prototype.cpp',
    'src/large_document_history_prototype.cpp',
  ]
  executable(
    'plainroot-editor-large-document-probe',
    large_document_source_files + [
      'src/large_document_edit_demo.cpp',
      'src/large_document_benchmark.cpp',
      'src/large_document_probe.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: [core_dep, prototype_threads_dep],
    install: false,
  )

  large_document_editable_source_test = executable(
    'plainroot-editor-large-document-editable-source-test',
    large_document_source_files + [
      'tests/large_document_editable_source_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: [core_dep, prototype_threads_dep],
    install: false,
  )
  test(
    'large-document editable source contract',
    large_document_editable_source_test,
    args: [meson.current_build_dir()],
    timeout: 30,
  )

  large_document_oversized_line_test = executable(
    'plainroot-editor-large-document-oversized-line-test',
    large_document_source_files + [
      'tests/large_document_oversized_line_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: [core_dep, prototype_threads_dep],
    install: false,
  )
  test(
    'large-document oversized-line metadata and byte preservation',
    large_document_oversized_line_test,
    args: [meson.current_build_dir()],
    timeout: 60,
  )

  large_document_partial_index_test = executable(
    'plainroot-editor-large-document-partial-index-test',
    large_document_source_files + [
      'tests/large_document_partial_index_test.cpp',
    ],
    include_directories: include_directories('src'),
    dependencies: [core_dep, prototype_threads_dep],
    install: false,
  )
  test(
    'large-document editing during background indexing',
    large_document_partial_index_test,
    args: [meson.current_build_dir()],
    timeout: 90,
  )
endif

install_data(
  'data/org.plainroot.Editor.desktop',
  install_dir: get_option('datadir') / 'applications',
)
