import engrave_mcp.host;
import engrave_mcp.types;

int main(int argc, char **argv) {
    music::enable_test_hooks();
    return music::run_server(argc, argv);
}
