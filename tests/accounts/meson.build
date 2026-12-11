# Sign-in, stream information and chat against fake platforms, and the network
# classes against loopback sockets. Nothing here leaves the machine.
if is_variable('obsunix_accounts_dep')
  accounts_tests = executable(
    'obsunix-accounts-tests',
    'test_accounts.cpp',
    include_directories: include_directories('../../src/platform/accounts'),
    dependencies: [obsunix_accounts_dep, obsunix_fixtures_dep, obsunix_test_main_dep],
  )
  test('platform accounts', accounts_tests, suite: 'accounts')
endif
