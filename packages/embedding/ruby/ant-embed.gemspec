# frozen_string_literal: true

require_relative "lib/ant/version"

Gem::Specification.new do |spec|
  spec.name = "ant-embed"
  spec.version = Ant::VERSION
  spec.summary = "Embed the Ant JavaScript runtime in Ruby"
  spec.description = "Ruby bindings for the Ant JavaScript runtime's embedding ABI, loaded through Fiddle with no compiled extension."
  spec.authors = ["Ant contributors"]
  spec.license = "MIT"
  spec.required_ruby_version = ">= 3.3"

  spec.files = Dir["lib/**/*.rb", "examples/*.rb", "README.md"]
  spec.require_paths = ["lib"]

  spec.add_dependency "fiddle", ">= 1.1.2"
end
