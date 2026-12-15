# No replication (ADR 0115): a game that has none sends its own messages, or plays alone.
dream_add_module(net_replication null SOURCES src/null_replication.cpp)
