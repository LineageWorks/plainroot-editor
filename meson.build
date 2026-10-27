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
ui_dep = dependency('plainroot-ui', version: '>= 0.24.0')
core_dep = dependency('plainroot-core', version: '>= 0.5.0')
i18n_dep = dependency('plainroot-i18n', version: '>= 0.1.0')

subdir('po')

executable(
  'plainroot-editor',
  [
    'src/main.cpp',
    'src/document.cpp',
    'src/document_io.cpp',
    'src/editor_ui.cpp',
    'src/editor_ui_actions.cpp',
    'src/editor_ui_menu.cpp',
    'src/editor_ui_chooser.cpp',
    'src/editor_ui_folder.cpp',
    'src/editor_ui_files.cpp',
    'src/editor_ui_dirty.cpp',
    'src/editor_ui_async.cpp',
    'src/editor_ui_watch.cpp',
    'src/editor_ui_search.cpp',
  ],
  include_directories: include_directories('src'),
  dependencies: [toolkit_dep, ui_dep, core_dep, i18n_dep],
  install: true,
)

install_data(
  'data/org.plainroot.Editor.desktop',
  install_dir: get_option('datadir') / 'applications',
)
