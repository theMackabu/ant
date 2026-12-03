masks_h = custom_target('masks_h',
  input: 'masks.h.in', output: 'masks.h',
  command: [node, files('../meson/defgen.mjs'), '@INPUT@', '@OUTPUT@', '@DEPFILE@'],
  depfile: 'masks.h.d',
)

masks_dep = declare_dependency(sources: masks_h)
