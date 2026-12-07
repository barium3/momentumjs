window.compilerAssetCollectionPass = (function () {
  var DEFAULT_FONT = "Arial";

  function ensureAssetCollection() {
    return {
      images: [],
      fonts: [],
      tables: [],
      json: [],
      strings: [],
      bytes: [],
      xml: [],
      hasText: false,
    };
  }

  function pushUnique(list, value) {
    if (!value || list.indexOf(value) !== -1) return;
    list.push(value);
  }

  // Resolve common asset expressions without running sketch code in CEP. A name
  // that is declared twice (including a shadowing parameter) stays dynamic.
  function pathReader(program) {
    var names = new Map();
    var cache = new Map();
    function declare(pattern, init) {
      var bindings = [];
      window.compilerGlobalBindingsPass.collectNamesFromPattern(pattern, bindings);
      for (var name of bindings) names.set(name, names.has(name) ? null : init);
    }
    window.compilerAst.walk(program, function (node) {
      if (node.type === "VariableDeclaration") {
        for (var item of node.declarations) {
          declare(item.id, node.kind === "const" && item.id.type === "Identifier" ? item.init : null);
        }
      } else if (node.params) {
        declare(node.id, null);
        for (var param of node.params) declare(param, null);
      } else if (node.type === "CatchClause" || node.type === "ClassDeclaration" || node.type === "ClassExpression") {
        declare(node.param || node.id, null);
      }
    });
    function read(node) {
      if (!node) return null;
      if (node.type === "Literal") return typeof node.value === "string" ? node.value : null;
      if (node.type === "Identifier") {
        if (!cache.has(node.name)) {
          cache.set(node.name, null);
          cache.set(node.name, read(names.get(node.name)));
        }
        return cache.get(node.name);
      }
      if (node.type === "BinaryExpression" && node.operator === "+") {
        var left = read(node.left);
        var right = read(node.right);
        return left !== null && right !== null && left.length + right.length <= 32767 ? left + right : null;
      }
      if (node.type === "TemplateLiteral") {
        var text = node.quasis[0].value.cooked;
        for (var i = 0; i < node.expressions.length; i++) {
          var part = read(node.expressions[i]);
          if (part === null) return null;
          text += part + node.quasis[i + 1].value.cooked;
          if (text.length > 32767) return null;
        }
        return text;
      }
      return null;
    }
    return read;
  }

  function collect(program) {
    var assets = ensureAssetCollection();
    if (!program) return assets;
    var readPath = pathReader(program);

    window.compilerAst.walk(program, function (node) {
      if (!node || node.type !== "CallExpression") {
        return;
      }

      var funcName = window.compilerAst.getCalleeName(node.callee);
      if (!funcName) return;

      if (funcName === "text") {
        assets.hasText = true;
      }

      if (
        funcName !== "loadImage" &&
        funcName !== "textFont" &&
        funcName !== "loadTable" &&
        funcName !== "loadJSON" &&
        funcName !== "loadStrings" &&
        funcName !== "loadBytes" &&
        funcName !== "loadXML"
      ) {
        return;
      }

      var value = readPath(node.arguments && node.arguments[0]);
      if (!value) return;

      if (funcName === "loadImage") {
        pushUnique(assets.images, value);
      } else if (funcName === "textFont") {
        pushUnique(assets.fonts, value);
      } else if (funcName === "loadTable") {
        pushUnique(assets.tables, value);
      } else if (funcName === "loadJSON") {
        pushUnique(assets.json, value);
      } else if (funcName === "loadStrings") {
        pushUnique(assets.strings, value);
      } else if (funcName === "loadBytes") {
        pushUnique(assets.bytes, value);
      } else if (funcName === "loadXML") {
        pushUnique(assets.xml, value);
      }
    });

    if (assets.hasText && assets.fonts.length === 0) {
      assets.fonts.push(DEFAULT_FONT);
    }

    return assets;
  }

  return {
    collect: collect,
    defaultFont: DEFAULT_FONT,
  };
})();
