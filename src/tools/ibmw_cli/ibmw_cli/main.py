# Copyright (c) 2025-2026 IB-Robot Group & openEuler Embedded SIG & openharmony-robot sig_RoboFrame.
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

import argparse

from ibmw_cli.command.gen_command import GenCommand


def main(description=None):
    if description is None:
        description = 'This is the application generation tool for ibmw.'

    parser = argparse.ArgumentParser(description=description)
    subparsers = parser.add_subparsers(dest='command')

    # gen sub command
    gen_parser = subparsers.add_parser('gen', help='Generate the configured project')
    gen_parser.add_argument("-p", "--project_cfg", help="path of the configuration yaml file")
    gen_parser.add_argument("-o", "--output_dir", help="directory you want to output your files")

    args = parser.parse_args()

    if args.command == 'gen':
        generator = GenCommand()
        return generator.main(args=args)
    else:
        parser.print_help()
        return 0


if __name__ == '__main__':
    main()
