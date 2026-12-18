#include "nix/store/builtins.hh"
#include "nix/store/derivation/structured-attrs.hh"
#include "nix/fetchers/fetchers.hh"
#include "nix/fetchers/fetch-settings.hh"
#include "nix/util/archive.hh"
#include "nix/util/logging.hh"
#include "nix/store/store-open.hh"

#include <nlohmann/json.hpp>

namespace nix {

static void builtinFetchTree(const BuiltinBuilderContext & ctx)
{
    experimentalFeatureSettings.require(Xp::BuildTimeFetchTree);

    auto out = get(ctx.drv.outputs, "out");
    if (!out)
        throw Error("'builtin:fetch-tree' requires an 'out' output");

    if (auto type = derivation::type(ctx.drv); !(type.isFixed() || type.isImpure()))
        throw Error("'builtin:fetch-tree' must be a fixed-output or impure derivation");

    if (!ctx.drv.structuredAttrs)
        throw Error("'builtin:fetch-tree' must have '__structuredAttrs = true'");

    setenv("NIX_CACHE_HOME", ctx.tmpDirInSandbox.c_str(), 1);

    using namespace fetchers;

    fetchers::Settings myFetchSettings;
    myFetchSettings.accessTokens = fetchSettings.accessTokens.get();

    // FIXME: disable use of the git/tarball cache

    auto input = Input::fromAttrs(jsonToAttrs(ctx.drv.structuredAttrs->structuredAttrs.at("input")));

    writeToStderr(fmt("fetching '%s'...\n", input.to_string()));

    /* Functions like downloadFile() expect a store. We can't use the
       real one since we're in a forked process. FIXME: use recursive
       Nix's daemon so we can use the real store? */
    auto tmpStore = openStore(ctx.tmpDirInSandbox + "/nix");

    auto [accessor, lockedInput] = input.getAccessor(myFetchSettings, *tmpStore);

    auto source = sinkToSource([&](Sink & sink) { accessor->dumpPath(CanonPath::root, sink); });

    auto sink = RestoreSink::forPath(ctx.outputs.at("out"), /*startFsync=*/false);
    parseDump(sink, *source);
}

static RegisterBuiltinBuilder registerUnpackChannel("fetch-tree", builtinFetchTree);

} // namespace nix
