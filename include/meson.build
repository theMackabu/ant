masks_h = custom_target('masks_h',
  input: 'masks.h.in', output: 'masks.h',
  command: [node, files('../meson/defgen.mjs'), '@INPUT@', '@OUTPUT@', '@DEPFILE@'],
  depfile: 'masks.h.d',
)

async_context_macros_h = custom_target('async_context_macros_h',
  input: 'async_context_macros.h.in', output: 'async_context_macros.h',
  command: [node, files('../meson/defgen.mjs'), '@INPUT@', '@OUTPUT@', '@DEPFILE@'],
  depfile: 'async_context_macros.h.d',
)

masks_dep = declare_dependency(sources: masks_h)
async_context_macros_dep = declare_dependency(sources: async_context_macros_h)
